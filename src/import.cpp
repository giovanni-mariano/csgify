// STEP import. Reads a file through OCCT's STEP reader, optionally runs
// ShapeFix, and packages the result as a CadModel ready for the analyze
// and emit stages. Pure import — no Alea, no traversal of solids.

#include "engine_model.hpp"
#include "engine_internal.hpp"
#include "fnv.hpp"
#include "occt_document_guard.hpp"
#include "json_parser.hpp"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <Bnd_Box.hxx>
#include <BRepBndLib.hxx>
#include <BRepBuilderAPI_Copy.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepCheck.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepCheck_Result.hxx>
#include <BRepGProp.hxx>
#include <BRepTools.hxx>
#include <BRepTools_ReShape.hxx>
#include <BRep_Tool.hxx>
#include <GProp_GProps.hxx>
#include <gp_Trsf.hxx>
#include <TCollection_AsciiString.hxx>
#include <TDataStd_Name.hxx>
#include <TDF_Label.hxx>
#include <TDF_Tool.hxx>
#include <TDocStd_Document.hxx>
#include <IFSelect_ReturnStatus.hxx>
#include <NCollection_Sequence.hxx>
#include <Quantity_Color.hxx>
#include <ShapeFix_Shape.hxx>
#include <ShapeFix_Solid.hxx>
#include <Standard_Failure.hxx>
#include <STEPCAFControl_Reader.hxx>
#include <STEPControl_Reader.hxx>
#include <TopoDS_Shape.hxx>
#include <TopoDS.hxx>
#include <TopLoc_Location.hxx>
#include <TopAbs_ShapeEnum.hxx>
#include <TopExp_Explorer.hxx>
#include <TopExp.hxx>
#include <NCollection_IndexedMap.hxx>
#include <TopTools_ShapeMapHasher.hxx>
#include <UnitsMethods_LengthUnit.hxx>
#include <XCAFApp_Application.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_LengthUnit.hxx>
#include <XCAFDoc_ShapeTool.hxx>

namespace csgify {
namespace {

void add_diag(ConversionReport& report,
              DiagnosticSeverity severity,
              const std::string& code,
              const std::string& message,
              const std::string& label = {}) {
    report.diagnostics.push_back({severity, code, message, label});
}

std::string label_entry(const TDF_Label& label) {
    TCollection_AsciiString entry;
    TDF_Tool::Entry(label, entry);
    return entry.ToCString();
}

std::string label_name(const TDF_Label& label) {
    Handle(TDataStd_Name) name;
    if (!label.FindAttribute(TDataStd_Name::GetID(), name) || name.IsNull()) {
        return {};
    }
    return TCollection_AsciiString(name->Get(), '?').ToCString();
}

std::string node_id(std::size_t index) {
    std::ostringstream out;
    out << "asm:" << index;
    return out.str();
}

std::string semantic_id(const char* prefix, const std::string& value) {
    return std::string(prefix) + fnv1a128_hex(fnv1a128(value.data(), value.size()));
}

InstanceTransform instance_transform(const TopLoc_Location& location) {
    InstanceTransform result;
    const gp_Trsf& transform = location.Transformation();
    std::size_t offset = 0;
    for (int row = 1; row <= 3; ++row) {
        for (int column = 1; column <= 4; ++column) {
            result.values[offset++] = transform.Value(row, column);
        }
    }
    return result;
}

std::string local_geometry_digest(const TDF_Label& definition_label) {
    TopoDS_Shape shape = XCAFDoc_ShapeTool::GetShape(definition_label);
    if (shape.IsNull()) {
        return {};
    }
    // Prototype geometry is hashed in local coordinates and without mesh data,
    // so occurrence placement and triangulation do not invalidate reuse.
    shape.Location(TopLoc_Location());
    std::ostringstream serialized;
    BRepTools::Write(shape, serialized,
                     /*theWithTriangles=*/false,
                     /*theWithNormals=*/false,
                     TopTools_FormatVersion_CURRENT);
    if (!serialized) {
        return {};
    }
    const std::string bytes = serialized.str();
    return fnv1a128_hex(fnv1a128(bytes.data(), bytes.size()));
}

// Walk parent chain to build a path that disambiguates instances: at each
// level we append the label name (or the entry as a fallback), and if a
// sibling with the same name already exists we append the label entry to
// keep instances distinct. Stops when Father() becomes null or the root
// document label is reached.
std::string build_path_from_label(const TDF_Label& leaf) {
    std::vector<std::string> segments;
    for (TDF_Label cur = leaf; !cur.IsNull() && cur.Depth() > 0;
         cur = cur.Father()) {
        std::string name = label_name(cur);
        const std::string entry = label_entry(cur);
        if (name.empty()) {
            name = entry;
        } else {
            // Disambiguate same-named siblings by appending the entry tag.
            // The entry is globally unique, so identical-name instances
            // produce different segments.
            name += "#" + entry;
        }
        segments.push_back(name);
    }
    std::string path;
    for (auto it = segments.rbegin(); it != segments.rend(); ++it) {
        if (!path.empty()) path += "/";
        path += *it;
    }
    return path;
}

struct SolidOwner {
    TDF_Label occurrence;
    std::size_t node_index;
    std::size_t body_ordinal;
};

struct AssemblyIndex {
    std::unordered_map<TopoDS_Shape, std::vector<SolidOwner>,
                       TopTools_ShapeMapHasher, TopTools_ShapeMapHasher> owners;
    std::unordered_map<std::string, std::string> digests;
    bool inventory_only = false;
};

void collect_assembly_node(const TDF_Label& label, const TopLoc_Location& parent_location,
                           const std::string& parent_id, const std::string& parent_path,
                           AssemblyIndex& index, std::vector<AssemblyNode>& nodes,
                           bool duplicate_name = false) {
    TDF_Label definition;
    if (!XCAFDoc_ShapeTool::GetReferredShape(label, definition)) definition = label;
    const TopoDS_Shape placed = XCAFDoc_ShapeTool::GetShape(label);
    if (placed.IsNull()) return;
    const TopLoc_Location world = parent_location * placed.Location();
    AssemblyNode node;
    node.id = node_id(nodes.size() + 1);
    node.parent_id = parent_id;
    node.label_entry = label_entry(label);
    node.definition_entry = label_entry(definition);
    node.name = label_name(label);
    std::string segment = node.name.empty() ? node.label_entry : node.name;
    if (duplicate_name && !node.name.empty()) segment += "#" + node.label_entry;
    node.path = parent_path.empty() ? segment : parent_path + "/" + segment;
    const bool assembly = XCAFDoc_ShapeTool::IsAssembly(definition);
    node.kind = assembly ? "assembly" : "shape";
    node.transform = instance_transform(world);
    if (!assembly && !index.inventory_only) {
        auto entry = index.digests.try_emplace(node.definition_entry);
        if (entry.second) entry.first->second = local_geometry_digest(definition);
        node.geometry_digest = entry.first->second;
        node.geometry_digest_verified = !node.geometry_digest.empty();
    }
    const std::size_t node_index = nodes.size();
    nodes.push_back(node);
    if (assembly) {
        NCollection_Sequence<TDF_Label> components;
        XCAFDoc_ShapeTool::GetComponents(definition, components);
        std::unordered_map<std::string, std::size_t> name_counts;
        for (const TDF_Label& component : components) ++name_counts[label_name(component)];
        for (const TDF_Label& component : components)
            collect_assembly_node(component, world, node.id, node.path, index, nodes,
                                  name_counts[label_name(component)] > 1);
        return;
    }

    // Index the actual located bodies of this leaf. XCAF Search alone
    // cannot recover the occurrence of a child of a multi-solid part.
    std::size_t ordinal = 0;
    for (TopExp_Explorer it(placed.Moved(parent_location), TopAbs_SOLID); it.More(); it.Next())
        index.owners[it.Current()].push_back({label, node_index, ++ordinal});
}

// Geometric identity used as a soft-match key on replay. Rounded values
// are caller's concern; the raw doubles are stored and rounded only at
// comparison time. See [[project-priorities]] and the
// DECISION_LOG_AND_RECIPE doc for the rationale.
ShapeFingerprint compute_fingerprint(const TopoDS_Shape& solid) {
    ShapeFingerprint fp;

    GProp_GProps vol_props;
    BRepGProp::VolumeProperties(solid, vol_props);
    fp.volume = std::abs(vol_props.Mass());

    GProp_GProps area_props;
    BRepGProp::SurfaceProperties(solid, area_props);
    fp.surface_area = std::abs(area_props.Mass());

    const gp_Pnt c = vol_props.CentreOfMass();
    fp.centroid_x = c.X();
    fp.centroid_y = c.Y();
    fp.centroid_z = c.Z();

    Bnd_Box box;
    BRepBndLib::Add(solid, box);
    if (!box.IsVoid()) {
        double xmin, ymin, zmin, xmax, ymax, zmax;
        box.Get(xmin, ymin, zmin, xmax, ymax, zmax);
        const double dx = xmax - xmin;
        const double dy = ymax - ymin;
        const double dz = zmax - zmin;
        fp.bbox_diagonal = std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    int face_count = 0;
    for (TopExp_Explorer fexp(solid, TopAbs_FACE); fexp.More(); fexp.Next()) {
        ++face_count;
    }
    fp.face_count = face_count;
    fp.valid = true;
    return fp;
}

// Single explorer-driven pass. For each solid in TopExp order (the engine's
// load-bearing solid:N invariant), join its located shape to the assembly leaf.
void populate_solid_metadata(const Handle(XCAFDoc_ShapeTool)& shape_tool,
                             const Handle(XCAFDoc_ColorTool)& color_tool,
                             const TopoDS_Shape& root, const AssemblyIndex& index,
                             std::vector<AssemblyNode>& nodes, std::vector<ShapeMetadata>* metadata) {
    std::size_t solid_index = 0;
    for (TopExp_Explorer exp(root, TopAbs_SOLID); exp.More(); exp.Next()) {
        ++solid_index;
        ShapeMetadata m;
        m.shape_id = "solid:" + std::to_string(solid_index);

        if (!shape_tool.IsNull()) {
            TDF_Label owner, label;
            const auto found = index.owners.find(exp.Current());
            if (found != index.owners.end() && found->second.size() == 1) {
                const SolidOwner& match = found->second.front();
                owner = match.occurrence;
                auto& node = nodes[match.node_index];
                if (node.shape_id.empty()) node.shape_id = m.shape_id;
                m.assembly_node_id = node.id;
                m.definition_body_ordinal = match.body_ordinal;
                m.hierarchy_path = node.path;
            }
            if (found == index.owners.end() || !color_tool.IsNull()) {
                shape_tool->Search(exp.Current(), label, true, true, true);
                if (found == index.owners.end()) owner = label;
            }
            if (!owner.IsNull()) {
                if (label.IsNull()) label = owner;
                m.component_entry = label_entry(owner);
                m.name = label_name(owner);
                if (m.hierarchy_path.empty()) m.hierarchy_path = build_path_from_label(owner);
                TDF_Label definition;
                if (!XCAFDoc_ShapeTool::GetReferredShape(owner, definition))
                    definition = label;
                m.definition_name = label_name(definition);
                if (!color_tool.IsNull()) {
                    Quantity_Color color;
                    const auto label_color = [&](const TDF_Label& target) {
                        return color_tool->GetColor(target, XCAFDoc_ColorSurf, color)
                            || color_tool->GetColor(target, XCAFDoc_ColorGen, color);
                    };
                    double r, g, b;
                    if (color_tool->GetInstanceColor(exp.Current(), XCAFDoc_ColorSurf, color)
                        || color_tool->GetInstanceColor(exp.Current(), XCAFDoc_ColorGen, color)
                        || label_color(owner) || label_color(label)
                        || label_color(definition)) {
                        color.Values(r, g, b, Quantity_TOC_sRGB);
                        std::ostringstream rgb;
                        rgb << '#' << std::hex << std::uppercase << std::setfill('0');
                        for (const double channel : {r, g, b})
                            rgb << std::setw(2) << std::lround(channel * 255.0);
                        m.step_color = rgb.str();
                    }
                }
            }
        }

        if (!index.inventory_only) m.fingerprint = compute_fingerprint(exp.Current());

        metadata->push_back(m);
    }
}

struct ImportedShape {
    TopoDS_Shape shape;
    std::string source_digest;
    std::vector<AssemblyNode> assembly;
    std::vector<ShapeMetadata> solid_metadata;
    StringTable strings;
    std::vector<EntityMetadata> metadata;
    std::vector<ComponentDefinition> component_definitions;
    std::vector<ComponentInstance> component_instances;
    // Length unit captured from the XCAF document (or via the
    // XCAFDoc_LengthUnit attribute if the document carries one). Empty
    // name + 1.0 factor means "could not determine; assume native".
    std::string length_unit;
    double length_unit_to_mm = 1.0;
};

void populate_semantic_model(ImportedShape* imported) {
    std::unordered_set<std::string> definitions;
    for (AssemblyNode& node : imported->assembly) {
        const std::string source_key = imported->source_digest.empty()
            ? std::string("unknown-source") : imported->source_digest;
        node.definition_id = semantic_id(
            "def:", source_key + "|" + node.definition_entry);
        node.instance_id = semantic_id(
            "inst:", source_key + "|" + node.parent_id + "|"
                + node.label_entry + "|" + node.path);
        EntityMetadata metadata;
        metadata.id = static_cast<MetadataId>(imported->metadata.size() + 1);
        metadata.stable_name = imported->strings.intern(
            node.kind == "shape"
                ? node.instance_id
                : semantic_id("assembly:", source_key + "|" + node.path));
        metadata.display_name = imported->strings.intern(node.name);
        metadata.source_cad_label = imported->strings.intern(node.label_entry);
        metadata.source_component_path = imported->strings.intern(node.path);
        metadata.annotations.push_back({
            imported->strings.intern("source_definition_entry"),
            imported->strings.intern(node.definition_entry),
            AnnotationOrigin::cad,
            MetadataReviewState::informational,
            false,
        });
        metadata.annotations.push_back({
            imported->strings.intern("source_document_digest"),
            imported->strings.intern(imported->source_digest),
            AnnotationOrigin::csgify,
            MetadataReviewState::informational,
            false,
        });
        node.metadata_id = metadata.id;
        imported->metadata.push_back(std::move(metadata));

        if (node.kind != "shape") {
            continue;
        }

        if (definitions.insert(node.definition_id).second) {
            ComponentDefinition definition;
            definition.id = node.definition_id;
            definition.source_definition_key =
                imported->strings.intern(node.definition_entry);
            definition.geometry_digest = node.geometry_digest;
            definition.geometry_digest_verified = node.geometry_digest_verified;
            definition.metadata_id = node.metadata_id;
            imported->component_definitions.push_back(std::move(definition));
        }

        ComponentInstance instance;
        instance.id = node.instance_id;
        instance.definition_id = node.definition_id;
        instance.parent_assembly_id = node.parent_id;
        instance.source_shape_id = node.shape_id;
        instance.transform = node.transform;
        instance.metadata_id = node.metadata_id;
        imported->component_instances.push_back(std::move(instance));
    }
}

// Map the meter-scale factor returned by XCAFDoc_DocumentTool::GetLengthUnit
// to a short unit label (the value is the size of one internal unit in
// metres). Returns empty string if no exact match; in that case we still
// store the numeric factor so downstream code can reason about it.
const char* unit_name_from_meter_factor(double f) {
    constexpr double eps = 1.0e-9;
    auto close = [eps](double a, double b) {
        return std::abs(a - b) <= eps + eps * std::abs(b);
    };
    if (close(f, 1.0))            return "m";
    if (close(f, 0.001))          return "mm";
    if (close(f, 0.01))           return "cm";
    if (close(f, 1000.0))         return "km";
    if (close(f, 1.0e-6))         return "micron";
    if (close(f, 0.0254))         return "in";
    if (close(f, 0.3048))         return "ft";
    if (close(f, 1609.344))       return "mile";
    if (close(f, 2.54e-5))        return "mil";
    if (close(f, 2.54e-8))        return "microinch";
    return "";
}

ImportedShape read_step_shape(const std::string& step_path, ConversionReport& report,
                              bool read_material_colors, bool inventory_only = false) {
    const std::string source_digest = inventory_only ? std::string{} : fnv1a128_file_hex(step_path);
    STEPCAFControl_Reader reader;
    if (read_material_colors) reader.SetSHUOMode(true);
    const IFSelect_ReturnStatus status = reader.ReadFile(step_path.c_str());
    if (status != IFSelect_RetDone) {
        add_diag(report, DiagnosticSeverity::error, "step_read_failed",
                 "OCCT could not read the STEP file: " + step_path);
        return {};
    }

    const int roots = reader.NbRootsForTransfer();
    Handle(TDocStd_Document) doc;
    const Handle(XCAFApp_Application) application =
        XCAFApp_Application::GetApplication();
    application->NewDocument("MDTV-XCAF", doc);
    detail::XcafDocumentGuard document_guard(application, doc);
    if (roots <= 0 || !reader.Transfer(doc)) {
        add_diag(report, DiagnosticSeverity::error, "step_transfer_failed",
                 "OCCT did not transfer any STEP roots.");
        return {};
    }

    ImportedShape imported;
    imported.source_digest = source_digest;
    imported.shape = reader.Reader().OneShape();

    // STEP length unit. Prefer the XCAFDoc_LengthUnit attribute if the
    // file carries one (it has both a name and a scale); otherwise fall
    // back to GetLengthUnit, which returns the meter-scale factor. If
    // neither is available, leave the fields empty and let downstream
    // code surface the ambiguity as a diagnostic.
    Handle(XCAFDoc_LengthUnit) length_unit_attr;
    if (doc->Main().FindAttribute(XCAFDoc_LengthUnit::GetID(), length_unit_attr)
        && !length_unit_attr.IsNull() && !length_unit_attr->IsEmpty()) {
        imported.length_unit = length_unit_attr->GetUnitName().ToCString();
        // GetUnitValue() returns the scale to metres; convert to mm.
        imported.length_unit_to_mm = length_unit_attr->GetUnitValue() * 1000.0;
    } else {
        double meters = 0.0;
        if (XCAFDoc_DocumentTool::GetLengthUnit(doc, meters) && meters > 0.0) {
            const char* name = unit_name_from_meter_factor(meters);
            if (name && name[0]) {
                imported.length_unit = name;
            }
            imported.length_unit_to_mm = meters * 1000.0;
        }
    }

    Handle(XCAFDoc_ShapeTool) shape_tool =
        XCAFDoc_DocumentTool::ShapeTool(doc->Main());

    // Solid metadata is anchored on the TopExp_Explorer order of the root
    // shape, which defines solid:N throughout the engine.
    Handle(XCAFDoc_ColorTool) colors;
    if (read_material_colors) colors = XCAFDoc_DocumentTool::ColorTool(doc->Main());
    AssemblyIndex index;
    index.inventory_only = inventory_only;
    if (!shape_tool.IsNull()) {
        NCollection_Sequence<TDF_Label> free_shapes;
        shape_tool->GetFreeShapes(free_shapes);
        std::unordered_map<std::string, std::size_t> name_counts;
        for (const TDF_Label& root : free_shapes) ++name_counts[label_name(root)];
        for (const TDF_Label& root : free_shapes)
            collect_assembly_node(root, {}, {}, {}, index, imported.assembly,
                                  name_counts[label_name(root)] > 1);
    }
    populate_solid_metadata(shape_tool, colors, imported.shape, index,
                            imported.assembly, &imported.solid_metadata);
    if (!inventory_only && !shape_tool.IsNull()) {
        populate_semantic_model(&imported);
    }
    return imported;
}

using ShapeIndex = NCollection_IndexedMap<TopoDS_Shape, TopTools_ShapeMapHasher>;

void report_invalid_edges(const TopoDS_Shape& solid, BRepCheck_Analyzer& analyzer,
                          const std::string& id, double tolerance,
                          ConversionReport& report) {
    std::size_t solid_index = 0;
    if (!detail::parse_solid_id(id, &solid_index)) return;
    ShapeIndex edges;
    TopExp::MapShapes(solid, TopAbs_EDGE, edges);
    std::vector<std::vector<std::size_t>> adjacent(edges.Extent() + 1);
    std::size_t face_index = 0;
    for (TopExp_Explorer faces(solid, TopAbs_FACE); faces.More(); faces.Next()) {
        ++face_index;
        ShapeIndex face_edges;
        TopExp::MapShapes(faces.Current(), TopAbs_EDGE, face_edges);
        for (const auto& edge : face_edges)
            adjacent[edges.FindIndex(edge)].push_back(face_index);
    }
    for (int i = 1; i <= edges.Extent(); ++i) {
        const auto edge = TopoDS::Edge(edges(i));
        const auto result = analyzer.Result(edge);
        std::ostringstream status;
        const auto append_status = [&](const auto& statuses) {
            for (const auto value : statuses) {
                if (value == BRepCheck_NoError) continue;
                status << ' ';
                BRepCheck::Print(value, status);
            }
        };
        if (!result.IsNull()) {
            append_status(result->Status());
            for (result->InitContextIterator(); result->MoreShapeInContext();
                 result->NextShapeInContext()) {
                append_status(result->StatusOnShape());
            }
        }
        const double measured = BRep_Tool::Tolerance(edge);
        if (status.str().empty() && measured <= tolerance) continue;
        const std::string edge_id = "edge:" + std::to_string(solid_index)
            + '.' + std::to_string(i);
        std::ostringstream message;
        message << "Edge " << edge_id << ", tolerance " << measured << ", adjacent faces";
        for (const auto index : adjacent[i])
            message << ' ' << detail::face_id(solid_index, index);
        message << ", OCCT status" << (status.str().empty() ? " NoError" : status.str());
        report.diagnostics.push_back({DiagnosticSeverity::warning, "brep_edge_defect",
                                      message.str(), id, edge_id});
    }
}

void prepare_selected_solid(TopoDS_Shape& root, const ConversionOptions& options,
                            ConversionReport& report) {
    const auto& id = options.repair_solid_id;
    std::vector<TopoDS_Shape> originals;
    std::size_t target_index = 0;
    for (TopExp_Explorer it(root, TopAbs_SOLID); it.More(); it.Next()) {
        originals.push_back(it.Current());
        if (id == "solid:" + std::to_string(originals.size()))
            target_index = originals.size();
    }
    if (target_index == 0) {
        add_diag(report, DiagnosticSeverity::error, "brep_repair_target_missing",
                 "Select a transferred solid by its solid:N identifier.", id);
        return;
    }
    const auto& original = originals[target_index - 1];
    const double limit = options.repair_max_tolerance == 0.0
        ? options.linear_tolerance : options.repair_max_tolerance;
    if (!std::isfinite(limit) || limit < options.linear_tolerance) {
        add_diag(report, DiagnosticSeverity::error, "brep_repair_tolerance_invalid",
                 "Repair tolerance must be finite and at least the linear tolerance.", id);
        return;
    }
    BRepCheck_Analyzer analyzer(original);
    if (analyzer.IsValid()) {
        add_diag(report, DiagnosticSeverity::info, "brep_repair_already_valid",
                 "The selected solid is valid.", id);
        return;
    }
    report_invalid_edges(original, analyzer, id, options.linear_tolerance, report);
    try {
        BRepBuilderAPI_Copy copy(original, true, false);
        ShapeFix_Solid fixer(TopoDS::Solid(copy.Shape()));
        fixer.SetPrecision(options.linear_tolerance);
        fixer.SetMaxTolerance(limit);
        fixer.Perform();
        const auto repaired = fixer.Shape();
        if (repaired.IsNull() || repaired.ShapeType() != TopAbs_SOLID) {
            add_diag(report, DiagnosticSeverity::error, "brep_repair_rejected",
                     "The repair did not produce one solid.", id);
            return;
        }
        BRepCheck_Analyzer repaired_check(repaired);
        const auto before = compute_fingerprint(original);
        const auto after = compute_fingerprint(repaired);
        const double volume_delta = std::abs(after.volume - before.volume)
            / std::max(std::abs(before.volume), 1e-30);
        const double max_tolerance = BRep_Tool::MaxTolerance(repaired, TopAbs_EDGE);
        std::ostringstream evidence;
        evidence << "OCCT valid " << std::boolalpha << repaired_check.IsValid()
                 << ", face count " << before.face_count << " to " << after.face_count
                 << ", volume " << before.volume << " to " << after.volume
                 << ", relative volume change " << volume_delta
                 << ", maximum edge tolerance " << max_tolerance << " (limit " << limit << ')';
        if (!repaired_check.IsValid() || !std::isfinite(volume_delta)
            || volume_delta > options.decomposition_relative_volume_tolerance
            || max_tolerance > limit) {
            add_diag(report, DiagnosticSeverity::error, "brep_repair_rejected",
                     evidence.str(), id);
            return;
        }
        Handle(BRepTools_ReShape) replacement = new BRepTools_ReShape;
        replacement->ModeConsiderLocation() = true;
        replacement->Replace(original, repaired);
        const auto candidate = replacement->Apply(root);
        std::size_t index = 0;
        bool same_occurrences = true;
        for (TopExp_Explorer it(candidate, TopAbs_SOLID); it.More(); it.Next()) {
            ++index;
            if (index > originals.size()
                || !it.Current().IsSame(index == target_index ? repaired : originals[index - 1])) {
                same_occurrences = false;
                break;
            }
        }
        if (!same_occurrences || index != originals.size()) {
            add_diag(report, DiagnosticSeverity::error, "brep_repair_identity_changed",
                     "The repair could not preserve assembly occurrence identity.", id);
            return;
        }
        root = candidate;
        add_diag(report, DiagnosticSeverity::info, "brep_repair_accepted",
                 evidence.str(), id);
    } catch (const Standard_Failure& error) {
        add_diag(report, DiagnosticSeverity::error, "brep_repair_rejected",
                 error.what(), id);
    }
}

} // namespace

void detail::prepare_imported_brep(TopoDS_Shape& root, const ConversionOptions& options,
                                  ConversionReport& report) {
    if (!options.repair_solid_id.empty()) {
        prepare_selected_solid(root, options, report);
    } else if (options.heal_shape) {
        Handle(ShapeFix_Shape) fixer = new ShapeFix_Shape(root);
        fixer->Perform();
        root = fixer->Shape();
    }

    BRepCheck_Analyzer analyzer(root);
    if (!analyzer.IsValid()) {
        add_diag(report, DiagnosticSeverity::warning, "invalid_brep",
                 "OCCT reports that the transferred BRep is not fully valid; conversion will continue.");
        std::size_t index = 0;
        for (TopExp_Explorer it(root, TopAbs_SOLID); it.More(); it.Next()) {
            const std::string id = "solid:" + std::to_string(++index);
            if (id != options.repair_solid_id && !analyzer.IsValid(it.Current()))
                report_invalid_edges(it.Current(), analyzer, id, options.linear_tolerance, report);
        }
    }

}

const ShapeMetadata* detail::mapped_source_material(const CadModel& model,
                                                     const std::string& source) {
    std::size_t index = 0;
    if (!parse_solid_id(source, &index) || index == 0
        || index > model.solid_metadata.size()) return nullptr;
    const auto& entry = model.solid_metadata[index - 1];
    return entry.shape_id == source && entry.mapped_material_id > 0 ? &entry : nullptr;
}

namespace {
// Map from short unit label to the scale factor that converts a value
// in that unit to millimetres. Used by --units / --normalize-units.
double scale_to_mm_from_name(const std::string& name) {
    if (name == "mm") return 1.0;
    if (name == "cm") return 10.0;
    if (name == "m")  return 1000.0;
    if (name == "km") return 1000000.0;
    if (name == "micron") return 0.001;
    if (name == "in") return 25.4;
    if (name == "ft") return 304.8;
    if (name == "mile") return 1609344.0;
    if (name == "mil") return 0.0254;
    if (name == "microinch") return 0.0000254;
    return 0.0;
}

void apply_step_material_map(CadModel& model, const std::string& path) {
    struct Rule {
        std::string name;
        std::string label;
        std::string color;
        int material;
        double density;
    };
    std::vector<Rule> rules;
    try {
        std::ifstream input(path);
        if (!input) throw std::runtime_error("could not open " + path);
        std::ostringstream buffer;
        buffer << input.rdbuf();
        const std::string json = buffer.str();
        const auto parsed = JsonParser(json).parse();
        if (parsed->kind != JsonKind::array)
            throw std::runtime_error("expected an array of rules");
        std::unordered_set<std::string> names;
        for (const auto& entry : parsed->arr) {
            const auto read_selector = [&](const char* field) {
                const auto* value = entry->get(field);
                if (!value) return std::string{};
                if (value->kind != JsonKind::string || value->str.empty())
                    throw std::runtime_error(std::string(field) + " must be a nonempty string");
                return value->str;
            };
            auto name = read_selector("name");
            auto label = read_selector("label");
            auto color = read_selector("color");
            const auto* number = entry->get("material");
            const auto* density = entry->get("density");
            if (name.empty() || !names.insert(name).second
                || label.empty() == color.empty()
                || !number || number->kind != JsonKind::number || number->num < 1
                || number->num > std::numeric_limits<int>::max()
                || std::floor(number->num) != number->num
                || !density || density->kind != JsonKind::number
                || !std::isfinite(density->num) || density->num == 0.0) {
                throw std::runtime_error("each rule needs a unique name, one selector, "
                                         "a positive material number and nonzero density");
            }
            if (!color.empty()) {
                if (color.size() != 7 || color[0] != '#'
                    || color.find_first_not_of("0123456789ABCDEFabcdef", 1)
                        != std::string::npos) {
                    throw std::runtime_error("color must use #RRGGBB");
                }
                for (char& c : color) c = static_cast<char>(std::toupper(c));
            }
            rules.push_back({std::move(name), std::move(label), std::move(color),
                             static_cast<int>(number->num), density->num});
        }
    } catch (const std::exception& error) {
        model.diagnostics.push_back({DiagnosticSeverity::error, "material_map_invalid",
                                     error.what(), path});
        return;
    }

    std::unordered_set<int> registered;
    for (auto& solid : model.solid_metadata) {
        const Rule* selected = nullptr;
        int priority = 0;
        bool ambiguous = false;
        for (const auto& rule : rules) {
            int rank = 0;
            if (!rule.label.empty()) {
                if (rule.label == solid.hierarchy_path) rank = 4;
                else if (rule.label == solid.name) rank = 3;
                else if (rule.label == solid.definition_name) rank = 2;
            } else if (rule.color == solid.step_color) {
                rank = 1;
            }
            if (rank == 0 || rank < priority) continue;
            if (rank == priority) {
                ambiguous = true;
                continue;
            }
            selected = &rule;
            priority = rank;
            ambiguous = false;
        }
        const auto report_match = [&](DiagnosticSeverity severity, const char* code,
                                      const std::string& message) {
            model.diagnostics.push_back({severity, code, message,
                                         solid.hierarchy_path, solid.shape_id});
        };
        if (ambiguous) {
            report_match(DiagnosticSeverity::error, "material_map_ambiguous",
                         "Multiple material rules matched at the highest precedence.");
        } else if (!selected) {
            report_match(DiagnosticSeverity::warning, "material_map_unmatched",
                         "No material rule matched; using the conversion default.");
        } else {
            solid.mapped_material_id = selected->material;
            solid.mapped_density = selected->density;
            const auto material_id = "material:" + std::to_string(selected->material);
            if (registered.insert(selected->material).second
                && std::none_of(model.materials.begin(), model.materials.end(),
                    [&](const MaterialDefinition& material) { return material.id == material_id; })) {
                EntityMetadata metadata;
                metadata.id = static_cast<MetadataId>(model.metadata.size() + 1);
                metadata.stable_name = model.strings.intern(material_id);
                metadata.display_name = metadata.stable_name;
                metadata.annotations.push_back({
                    model.strings.intern("material_source"),
                    model.strings.intern("step_material_map"),
                    AnnotationOrigin::csgify,
                    MetadataReviewState::informational,
                    false,
                });
                MaterialDefinition material;
                material.id = material_id;
                material.metadata_id = metadata.id;
                model.metadata.push_back(std::move(metadata));
                model.materials.push_back(std::move(material));
            }
            report_match(DiagnosticSeverity::info, "material_map_match",
                         "Rule " + selected->name + " assigned material "
                         + std::to_string(selected->material) + ".");
        }
    }
    for (auto& instance : model.component_instances) {
        if (const auto* material = detail::mapped_source_material(model, instance.source_shape_id))
            instance.material_override = "material:" + std::to_string(material->mapped_material_id);
    }
}
} // namespace

CadModel read_step_assembly_inventory(const std::string& step_path) {
    CadModel model;
    ConversionReport report;
    auto imported = read_step_shape(step_path, report, false, true);
    model.root = std::move(imported.shape);
    model.assembly = std::move(imported.assembly);
    model.solid_metadata = std::move(imported.solid_metadata);
    model.diagnostics = std::move(report.diagnostics);
    return model;
}

CadModel load_step_model(const std::string& step_path,
                         const ConversionOptions& options) {
    CadModel model;
    model.source_path = step_path;

    ConversionReport load_report;
    ImportedShape imported = read_step_shape(step_path, load_report,
                                             !options.material_map_path.empty());
    if (!imported.shape.IsNull())
        detail::prepare_imported_brep(imported.shape, options, load_report);
    model.source_digest = std::move(imported.source_digest);
    model.root = imported.shape;
    model.assembly = imported.assembly;
    model.solid_metadata = imported.solid_metadata;
    model.strings = std::move(imported.strings);
    model.metadata = std::move(imported.metadata);
    model.component_definitions = std::move(imported.component_definitions);
    model.component_instances = std::move(imported.component_instances);
    model.length_unit = imported.length_unit;
    model.length_unit_to_mm = imported.length_unit_to_mm;
    model.diagnostics = load_report.diagnostics;

    MaterialDefinition default_material;
    default_material.id = "material:" + std::to_string(options.default_material_id);
    EntityMetadata material_metadata;
    material_metadata.id = static_cast<MetadataId>(model.metadata.size() + 1);
    material_metadata.stable_name = model.strings.intern(default_material.id);
    material_metadata.display_name = model.strings.intern("default material");
    material_metadata.annotations.push_back({
        model.strings.intern("material_source"),
        model.strings.intern("conversion_default"),
        AnnotationOrigin::csgify,
        MetadataReviewState::informational,
        false,
    });
    model.metadata.push_back(std::move(material_metadata));
    default_material.metadata_id = model.metadata.back().id;
    default_material.phase = MaterialPhase::unknown;
    default_material.density = options.default_density;
    model.materials.push_back(std::move(default_material));
    if (!options.material_map_path.empty() && !model.root.IsNull())
        apply_step_material_map(model, options.material_map_path);

    // --units NAME overrides the asserted unit name (no geometry change).
    // --scale X overrides the scale-to-mm factor (no geometry change).
    // Both are recorded as info diagnostics so the override is visible
    // in the report and decision log.
    if (!options.unit_override.empty()) {
        const double known = scale_to_mm_from_name(options.unit_override);
        const std::string before = model.length_unit;
        model.length_unit = options.unit_override;
        if (known > 0.0) {
            model.length_unit_to_mm = known;
        }
        model.diagnostics.push_back(
            {DiagnosticSeverity::info, "unit_override",
             "Length unit overridden by --units '" + options.unit_override
                 + "' (was '" + (before.empty() ? "unknown" : before) + "').",
             {}, {}, {}, {}});
    }
    if (options.unit_scale_to_mm_override > 0.0) {
        const double before = model.length_unit_to_mm;
        model.length_unit_to_mm = options.unit_scale_to_mm_override;
        std::ostringstream msg;
        msg << "Length-to-mm scale overridden by --scale "
            << options.unit_scale_to_mm_override
            << " (was " << before << ").";
        model.diagnostics.push_back(
            {DiagnosticSeverity::info, "unit_scale_override", msg.str(),
             {}, {}, {}, {}});
    }

    // --normalize-units NAME actually rescales geometry. This is a
    // mutating operation and is logged at info severity. The factor
    // applied is (current model unit -> target unit), so a model in
    // cm normalized to mm gets a 10x scale, and the report afterwards
    // claims the target unit.
    if (!options.normalize_to_unit.empty() && !model.root.IsNull()) {
        const double target_to_mm = scale_to_mm_from_name(options.normalize_to_unit);
        if (target_to_mm <= 0.0) {
            model.diagnostics.push_back(
                {DiagnosticSeverity::error, "unit_normalize_unknown_target",
                 "--normalize-units '" + options.normalize_to_unit
                     + "' is not a recognized unit name.",
                 {}, {}, {}, {}});
        } else if (model.length_unit_to_mm > 0.0) {
            const double factor = model.length_unit_to_mm / target_to_mm;
            if (std::abs(factor - 1.0) > 1.0e-12) {
                gp_Trsf trsf;
                trsf.SetScaleFactor(factor);
                BRepBuilderAPI_Transform xform(model.root, trsf, /*copy=*/true);
                if (xform.IsDone()) {
                    model.root = xform.Shape();
                    // Recognition transports repeated geometry between these
                    // world placements in the working length unit.
                    auto scale_translation = [factor](InstanceTransform& transform) {
                        for (const int col : {3, 7, 11}) transform.values[col] *= factor;
                    };
                    for (auto& node : model.assembly) scale_translation(node.transform);
                    for (auto& inst : model.component_instances) scale_translation(inst.transform);
                    std::ostringstream msg;
                    msg << "Geometry rescaled from "
                        << (model.length_unit.empty() ? "unknown"
                                                      : model.length_unit)
                        << " to " << options.normalize_to_unit
                        << " (factor=" << factor << ").";
                    model.diagnostics.push_back(
                        {DiagnosticSeverity::info, "unit_normalized",
                         msg.str(), {}, {}, {}, {}});
                    model.length_unit = options.normalize_to_unit;
                    model.length_unit_to_mm = target_to_mm;
                } else {
                    model.diagnostics.push_back(
                        {DiagnosticSeverity::error, "unit_normalize_failed",
                         "BRepBuilderAPI_Transform did not complete the "
                         "rescale; geometry left untouched.",
                         {}, {}, {}, {}});
                }
            }
        }
    }

    if (model.length_unit.empty() && !model.root.IsNull()) {
        model.diagnostics.push_back(
            {DiagnosticSeverity::warning, "step_unit_unknown",
             "STEP file did not declare a length unit; values are reported "
             "in OCCT's native units (mm). Use --units or --normalize-units "
             "to override.",
             {}, {}, {}, {}});
    }
    return model;
}

} // namespace csgify
