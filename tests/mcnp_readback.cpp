#include "decompose.hpp"
#include "decomposition_worker.hpp"
#include "engine_model.hpp"
#include "occt_document_guard.hpp"
#include "material_inventory.hpp"
#include "recipe.hpp"
#include "replay.hpp"
#include "csgify/session.hpp"

#include <alea_mcnp.h>

#include <BRepAlgoAPI_Cut.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepBuilderAPI_Transform.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeRevol.hxx>
#include <BRepBuilderAPI_MakeFace.hxx>
#include <BRepBuilderAPI_MakePolygon.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRepPrimAPI_MakeTorus.hxx>
#include <BRep_Builder.hxx>
#include <Quantity_Color.hxx>
#include <STEPCAFControl_Writer.hxx>
#include <STEPControl_Writer.hxx>
#include <TDataStd_Name.hxx>
#include <TDocStd_Document.hxx>
#include <TopExp_Explorer.hxx>
#include <TopoDS_Compound.hxx>
#include <TopoDS.hxx>
#include <XCAFApp_Application.hxx>
#include <XCAFDoc_ColorTool.hxx>
#include <XCAFDoc_DocumentTool.hxx>
#include <XCAFDoc_ShapeTool.hxx>
#include <gp_Ax2.hxx>
#include <gp_Trsf.hxx>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>
#include <unistd.h>

namespace {

struct FixtureFiles {
    std::filesystem::path step = std::filesystem::temp_directory_path()
        / ("csgify-mcnp-readback-" + std::to_string(::getpid()) + ".step");
    std::filesystem::path deck = step.parent_path() / (step.stem().string() + ".i");

    ~FixtureFiles() {
        std::error_code error;
        std::filesystem::remove(step, error);
        std::filesystem::remove(deck, error);
    }
};

bool readback_matches(alea_system_t* system, const TopoDS_Shape& cad,
                      const std::vector<gp_Pnt>& points, double cad_to_cm,
                      bool report_mismatch = true) {
    if (!system) return false;
    BRepClass3d_SolidClassifier classifier(cad);
    for (const auto& point : points) {
        classifier.Perform(point, 1e-7);
        const auto state = classifier.State();
        if (state != TopAbs_IN && state != TopAbs_OUT) {
            std::cerr << "OCCT probe is on or unknown at " << point.X() << ' '
                      << point.Y() << ' ' << point.Z() << '\n';
            return false;
        }
        bool in_deck = false;
        for (std::size_t i = 0; i < alea_cell_count(system); ++i) {
            int material_id;
            alea_node_id_t region;
            if (alea_cell_get(system, i, nullptr, &material_id, nullptr, nullptr,
                              nullptr, &region) != 0) return false;
            if (material_id > 0 && alea_point_inside(system, region,
                    point.X() * cad_to_cm, point.Y() * cad_to_cm, point.Z() * cad_to_cm)) {
                in_deck = true;
                break;
            }
        }
        if (in_deck != (state == TopAbs_IN)) {
            if (report_mismatch) {
                std::cerr << "Probe " << point.X() << ' ' << point.Y() << ' ' << point.Z()
                          << " CAD inside=" << (state == TopAbs_IN)
                          << " MCNP inside=" << in_deck << " scale=" << cad_to_cm << '\n';
            }
            return false;
        }
    }
    return true;
}

bool round_trip(const TopoDS_Shape& source, const std::vector<gp_Pnt>& probes,
                const std::string& unit, const std::string& feature) {
    FixtureFiles files;
    csgify::ConversionOptions options;
    options.default_density = -1.0;
    options.normalize_to_unit = unit;
    csgify::CadModel model;
    if (feature == "cone") {
        // Preserve the mirrored analytic support through emission.
        // OCCT's STEP transfer can represent this reflected fixture as a shell.
        model.length_unit = unit;
        model.length_unit_to_mm = unit == "mm" ? 1.0 : 10.0;
        gp_Trsf units;
        units.SetScale(gp::Origin(), 1.0 / model.length_unit_to_mm);
        model.root = BRepBuilderAPI_Transform(source, units, true).Shape();
    } else {
        STEPControl_Writer writer;
        if (writer.Transfer(source, feature == "profiled tube" ? STEPControl_ManifoldSolidBrep : STEPControl_AsIs) != IFSelect_RetDone
            || writer.Write(files.step.c_str()) != IFSelect_RetDone) return false;
        model = csgify::load_step_model(files.step.string(), options);
    }
    TopExp_Explorer solids(model.root, TopAbs_SOLID);
    if (!solids.More()) {
        std::cerr << "No STEP solid for " << feature << '\n';
        for (const auto& diagnostic : model.diagnostics)
            std::cerr << diagnostic.code << " " << diagnostic.message << '\n';
        return false;
    }
    const TopoDS_Shape cad = solids.Current();
    solids.Next();
    if (solids.More()) {
        std::cerr << "More than one STEP solid for " << feature << '\n';
        return false;
    }
    if (feature == "shoulder") {
        const auto before = csgify::convert_model(model, options);
        if (before.report.ok()
            || !csgify::decompose_solid_revolution(model, "solid:1", options)
            || model.decomposed_pieces.size() != 2) {
            std::cerr << "rounded shaft shoulder did not require exactly one axial cut\n";
            for (const auto& diagnostic : model.diagnostics)
                std::cerr << diagnostic.code << " " << diagnostic.message << '\n';
            return false;
        }
    }
    if (feature == "groove") {
        const auto before = csgify::convert_model(model, options);
        if (before.report.ok()
            || !csgify::decompose_solid_revolution(model, "solid:1", options)
            || model.cad_boolean_bodies.size() != 1) {
            std::cerr << "toroidal groove was not represented by a certified difference\n";
            return false;
        }
    }
    if ((feature == "annulus" || feature == "profiled tube")
        && !csgify::decompose_solid_pipe_annulus(model, "solid:1", options)) {
        for (const auto& diagnostic : model.diagnostics)
            std::cerr << diagnostic.code << " " << diagnostic.message << '\n';
        return false;
    }
    auto converted = csgify::convert_model(model, options);
    if (!converted.report.ok()
        || csgify::export_mcnp(converted.system.get(), files.deck.string()) != 0) {
        std::cerr << "Could not emit " << feature << ": " << alea_error() << '\n';
        for (const auto& diagnostic : converted.report.diagnostics)
            std::cerr << diagnostic.code << " " << diagnostic.message << '\n';
        return false;
    }
    if (feature == "shoulder" || feature == "groove" || feature == "profiled tube") {
        auto session = csgify::create_session(options);
        const auto document = csgify::load_step(*session, files.step.string());
        const auto fixed = csgify::decompose_to_fixed_point(
            *session, document, {}, csgify::ReportIdMode::local);
        if (!fixed.summary.exact || fixed.summary.actions_applied != 1
            || !csgify::emit_document(*session, document, files.deck.string()).ok) {
            std::cerr << "Fixed-point conversion failed for " << feature << '\n';
            for (const auto& diagnostic : fixed.command.report.diagnostics)
                std::cerr << diagnostic.code << " " << diagnostic.message << '\n';
            return false;
        }
    }

    const std::unique_ptr<mcnp_model_t, decltype(&mcnp_model_destroy)> parsed(
        mcnp_load(files.deck.c_str()), mcnp_model_destroy);
    if (!parsed) {
        std::cerr << "Could not load deck for " << feature << ": " << alea_error() << '\n';
        return false;
    }
    std::vector<gp_Pnt> working_points = probes;
    for (auto& point : working_points) {
        point.SetXYZ(point.XYZ() / model.length_unit_to_mm);
    }
    const double cad_to_cm = model.length_unit_to_mm / 10.0;
    if (!readback_matches(mcnp_model_system(parsed.get()), cad, working_points, cad_to_cm)
        || readback_matches(mcnp_model_system(parsed.get()), cad, working_points,
                            cad_to_cm * 10.0, false)) {
        std::cerr << "Classification check failed for " << feature << '\n';
        std::ifstream deck(files.deck);
        std::cerr << deck.rdbuf();
        return false;
    }

    if (feature == "cone") {
        alea_node_id_t region;
        auto* system = converted.system.get();
        if (alea_cell_get(system, 0, nullptr, nullptr, nullptr, nullptr, nullptr,
                          &region) != 0
            || alea_cell_set_region(system, 0, alea_complement(system, region)) != 0
            || mcnp_export_system(system, files.deck.c_str()) != 0) {
            std::cerr << "Could not export flipped region: " << alea_error() << '\n';
            return false;
        }
        const std::unique_ptr<mcnp_model_t, decltype(&mcnp_model_destroy)> flipped(
            mcnp_load(files.deck.c_str()), mcnp_model_destroy);
        if (!flipped || readback_matches(mcnp_model_system(flipped.get()),
                                        cad, working_points, cad_to_cm, false)) {
            std::cerr << "Could not validate flipped deck: " << alea_error() << '\n';
            std::ifstream deck(files.deck);
            std::cerr << deck.rdbuf();
            return false;
        }
    }
    return true;
}

bool test_timeout(const char* executable) {
    FixtureFiles files;
    BRep_Builder builder;
    TopoDS_Compound assembly;
    builder.MakeCompound(assembly);
    for (const double x : {0.0, 40.0}) {
        const auto block = BRepPrimAPI_MakeBox(gp_Pnt(x, 0, 0), 20, 20, 10).Solid();
        const auto notch = BRepPrimAPI_MakeBox(gp_Pnt(x + 10, 10, 0), 15, 15, 10).Solid();
        builder.Add(assembly, BRepAlgoAPI_Cut(block, notch).Shape());
    }
    STEPControl_Writer writer;
    if (writer.Transfer(assembly, STEPControl_AsIs) != IFSelect_RetDone
        || writer.Write(files.step.c_str()) != IFSelect_RetDone) return false;
    const auto marker = files.deck;
    if (::setenv("CSGIFY_TEST_STALL_MARKER", marker.c_str(), 1) != 0) return false;
    auto session = csgify::create_session();
    const auto document = csgify::load_step(*session, files.step.string());
    csgify::FixedPointDecompositionPolicy policy;
    policy.max_target_elapsed_ms = 1500;
    policy.decomposition_worker_executable = std::filesystem::absolute(executable).string();
    const auto result = csgify::decompose_to_fixed_point(
        *session, document, policy, csgify::ReportIdMode::local);
    ::unsetenv("CSGIFY_TEST_STALL_MARKER");
    for (const auto& diagnostic : result.command.report.diagnostics) {
        if (diagnostic.code == "decomposition_target_timeout"
            && result.summary.final_state.residual_count == 1
            && result.summary.actions_applied == 1
            && result.summary.iterations.front().target_id
                != diagnostic.shape_id) return true;
    }
    std::cerr << "timed-out target was not isolated from the second solid\n";
    return false;
}

bool test_import_repair() {
    auto solid = BRepPrimAPI_MakeBox(10, 10, 10).Solid();
    TopExp_Explorer edges(solid, TopAbs_EDGE);
    const auto edge = TopoDS::Edge(edges.Current());
    BRep_Builder builder;
    builder.SameParameter(edge, false);
    builder.UpdateEdge(edge, 1e-4);
    if (BRepCheck_Analyzer(solid).IsValid()) return false;

    csgify::ConversionOptions options;
    options.repair_solid_id = "solid:1";
    TopoDS_Shape candidate = solid;
    csgify::ConversionReport rejected;
    csgify::detail::prepare_imported_brep(candidate, options, rejected);
    if (!candidate.IsSame(solid) || rejected.ok()) return false;
    const bool found_edge = std::any_of(rejected.diagnostics.begin(), rejected.diagnostics.end(),
        [](const csgify::Diagnostic& diagnostic) {
            return diagnostic.code == "brep_edge_defect"
                && diagnostic.shape_id == "edge:1.1"
                && diagnostic.message.find("face:1.") != std::string::npos;
        });
    options.repair_max_tolerance = 0.001;
    csgify::ConversionReport accepted;
    csgify::detail::prepare_imported_brep(candidate, options, accepted);
    return found_edge && accepted.ok() && !candidate.IsSame(solid)
        && BRepCheck_Analyzer(candidate).IsValid() && !BRepCheck_Analyzer(solid).IsValid();
}

bool test_nested_multibody_occurrences() {
    FixtureFiles files;
    auto app = XCAFApp_Application::GetApplication();
    Handle(TDocStd_Document) doc;
    app->NewDocument("MDTV-XCAF", doc);
    csgify::detail::XcafDocumentGuard guard(app, doc);
    const auto shapes = XCAFDoc_DocumentTool::ShapeTool(doc->Main());
    const auto root = shapes->NewShape();
    const auto module = shapes->NewShape();
    TopoDS_Compound pair;
    BRep_Builder builder;
    builder.MakeCompound(pair);
    builder.Add(pair, BRepPrimAPI_MakeBox(2, 3, 4).Shape());
    builder.Add(pair, BRepPrimAPI_MakeBox(gp_Pnt(10, 0, 0), 3, 4, 5).Shape());
    const auto part = shapes->AddShape(pair, false);
    gp_Trsf local, second;
    local.SetTranslation(gp_Vec(0, 15, 0));
    second.SetTranslation(gp_Vec(80, 0, 0));
    TDataStd_Name::Set(shapes->AddComponent(module, part, TopLoc_Location(local)), "pair");
    TDataStd_Name::Set(shapes->AddComponent(root, module, {}), "left");
    TDataStd_Name::Set(shapes->AddComponent(root, module, TopLoc_Location(second)), "right");
    shapes->UpdateAssemblies();
    STEPCAFControl_Writer writer;
    if (!writer.Transfer(doc, STEPControl_AsIs)
        || writer.Write(files.step.c_str()) != IFSelect_RetDone) return false;

    csgify::ConversionOptions options;
    const auto model = csgify::load_step_model(files.step.string(), options);
    if (model.solid_metadata.size() != 4 || model.component_instances.size() != 2)
        return false;
    // Request different bodies in each occurrence. Cache keys must retain
    // the original body ordinal even when the analysis skips earlier solids.
    options.analysis_target_ids = {"solid:2", "solid:3"};
    const auto report = csgify::analyze_model(model, options);
    if (report.solids.size() != 2) return false;
    const auto& left = report.solids[0];
    const auto& right = report.solids[1];
    return left.name == "pair" && right.name == "pair"
        && left.hierarchy_path.find("/left/pair") != std::string::npos
        && right.hierarchy_path.find("/right/pair") != std::string::npos
        && !left.component_instance_id.empty() && !right.component_instance_id.empty()
        && left.component_instance_id != right.component_instance_id
        && left.component_definition_id == right.component_definition_id
        && std::abs(left.volume - 60) < 1e-6 && std::abs(right.volume - 24) < 1e-6
        && std::abs(right.bbox.xmin - 80) < 1e-5 && std::abs(right.bbox.ymin - 15) < 1e-5;
}

bool test_material_mapping() {
    FixtureFiles files;
    const auto box = BRepPrimAPI_MakeBox(20, 20, 10).Solid();
    const auto notch = BRepPrimAPI_MakeBox(gp_Pnt(10, 10, 0), 15, 15, 10).Solid();
    const auto part = BRepAlgoAPI_Cut(box, notch).Shape();
    auto application = XCAFApp_Application::GetApplication();
    Handle(TDocStd_Document) document;
    application->NewDocument("MDTV-XCAF", document);
    csgify::detail::XcafDocumentGuard guard(application, document);
    const auto shapes = XCAFDoc_DocumentTool::ShapeTool(document->Main());
    const auto colors = XCAFDoc_DocumentTool::ColorTool(document->Main());
    const auto assembly = shapes->NewShape();
    const auto definition = shapes->AddShape(part, false);
    colors->SetColor(definition, Quantity_Color(1, 0, 0, Quantity_TOC_sRGB),
                     XCAFDoc_ColorSurf);
    const auto left = shapes->AddComponent(assembly, definition, TopLoc_Location());
    TDataStd_Name::Set(left, "left instance");
    gp_Trsf placement;
    placement.SetTranslation(gp_Vec(40, 0, 0));
    const auto right = shapes->AddComponent(assembly, definition, TopLoc_Location(placement));
    TDataStd_Name::Set(right, "right instance");
    shapes->UpdateAssemblies();
    STEPCAFControl_Writer writer;
    if (!writer.Transfer(document, STEPControl_AsIs)
        || writer.Write(files.step.c_str()) != IFSelect_RetDone) return false;
    {
        std::ofstream map(files.deck);
        map << R"([
            {"name":"left", "label":"left instance", "material":7, "density":-2.5},
            {"name":"red", "color":"#ff0000", "material":8, "density":-3.5}
        ])";
    }
    csgify::ConversionOptions options;
    options.material_map_path = files.deck.string();
    options.union_decomposed_pieces = false;
    auto model = csgify::load_step_model(files.step.string(), options);
    if (model.solid_metadata.size() != 2) {
        std::cerr << "Expected two STEP occurrences, got " << model.solid_metadata.size() << '\n';
        return false;
    }
    for (const auto& solid : model.solid_metadata) {
        if (solid.mapped_material_id != (solid.name == "left instance" ? 7 : 8)
            || !csgify::decompose_solid_prismatic(model, solid.shape_id, options)) {
            std::cerr << "Mapping failed for " << solid.name << " color " << solid.step_color
                      << " material " << solid.mapped_material_id << '\n';
            return false;
        }
    }
    const auto inventory = csgify::measure_material_inventory(model, options);
    for (int material : {7, 8}) {
        const auto& row = inventory.at({material, ""});
        if (inventory.size() != 2 || std::abs(row.modeled_cm3 - 3.0) > 1e-8
            || row.assignments.at("STEP material map") < 2 || row.zero_density_bodies)
            return false;
    }
    const auto result = csgify::convert_model(model, options);
    if (!result.report.ok() || alea_cell_count(result.system.get()) < 4) {
        std::cerr << "Decomposed material fixture produced "
                  << alea_cell_count(result.system.get()) << " cells\n";
        for (const auto& diagnostic : result.report.diagnostics)
            std::cerr << diagnostic.code << " " << diagnostic.message << '\n';
        return false;
    }
    for (const auto& cell : result.handoff.cells) {
        if (cell.source_entity_ids.size() != 1) return false;
        const auto& source = cell.source_entity_ids.front();
        const auto occurrence = std::find_if(model.solid_metadata.begin(),
            model.solid_metadata.end(), [&](const csgify::ShapeMetadata& solid) {
                return solid.shape_id == source;
            });
        if (occurrence == model.solid_metadata.end()
            || cell.material_id != occurrence->mapped_material_id
            || cell.density != std::abs(occurrence->mapped_density)) {
            std::cerr << "Wrong material or density on daughter of " << source << '\n';
            return false;
        }
    }
    for (const auto& [x, expected] : {std::pair{0.5, 7}, {4.5, 8}}) {
        for (const double y : {0.5, 1.5}) {
            int material = 0;
            int cell;
            const auto found = alea_find_cell_at(result.system.get(), x, y, 0.5, &cell, &material);
            if (found != 0 || material != expected) {
                std::cerr << "Material probe " << x << ' ' << y << " found=" << found
                          << " material=" << material << " expected=" << expected << '\n';
                return false;
            }
        }
    }
    return true;
}

bool test_bore_healing() {
    const auto fail = [](int line) { std::cerr << "Bore healing assertion at line " << line << '\n'; return false; };
    FixtureFiles files;
    const gp_Ax2 axis(gp_Pnt(10, 10, 0), gp_Dir(0, 0, 1));
    const auto bore = BRepPrimAPI_MakeCylinder(axis, 2, 12).Solid();
    auto app = XCAFApp_Application::GetApplication();
    Handle(TDocStd_Document) cad;
    app->NewDocument("MDTV-XCAF", cad);
    csgify::detail::XcafDocumentGuard guard(app, cad);
    const auto shapes = XCAFDoc_DocumentTool::ShapeTool(cad->Main());
    for (double start : {0.0, 5.0}) {
        const auto box = BRepPrimAPI_MakeBox(gp_Pnt(0, 0, start), 20, 20, 5).Solid();
        const auto host = BRepAlgoAPI_Cut(box, bore).Shape();
        const auto label = shapes->AddShape(host, false);
        TDataStd_Name::Set(label, start == 0 ? "lower plate" : "upper plate");
    }
    const auto bolt = BRepPrimAPI_MakeCylinder(axis, 1.4, 10).Solid();
    TDataStd_Name::Set(shapes->AddShape(bolt, false), "bolt");
    const auto intruder = BRepPrimAPI_MakeSphere(gp_Pnt(11.7, 10, 9.5), 0.2).Solid();
    TDataStd_Name::Set(shapes->AddShape(intruder, false), "intruder");
    STEPCAFControl_Writer writer;
    if (!writer.Transfer(cad, STEPControl_AsIs)
        || writer.Write(files.step.c_str()) != IFSelect_RetDone) return fail(__LINE__);
    const auto materials = files.deck.string() + ".materials.json";
    struct RemoveMap {
        std::string path;
        ~RemoveMap() { std::filesystem::remove(path); }
    } remove_map{materials};
    std::ofstream(materials) << R"([
        {"name":"lower plate","label":"lower plate","material":7,"density":-2.5},
        {"name":"upper plate","label":"upper plate","material":8,"density":-3.5},
        {"name":"bolt","label":"bolt","material":9,"density":-4},
        {"name":"intruder","label":"intruder","material":10,"density":-5}
    ])";
    csgify::ConversionOptions options;
    options.material_map_path = materials;
    auto session = csgify::create_session(options);
    RemoveMap log{files.deck.string() + ".log"};
    RemoveMap recipe{files.deck.string() + ".lua"};
    RemoveMap replay_json{files.deck.string() + ".json"};
    csgify::attach_decision_log(*session, log.path, files.step.string());
    const auto doc = csgify::load_step(*session, files.step.string());
    const auto initial = csgify::analyze(*session, doc, csgify::ReportIdMode::local).report;
    if (initial.solids.size() != 4) return fail(__LINE__);
    std::vector<std::string> faces;
    std::string hardware, blocker;
    for (const auto& solid : initial.solids) {
        if (solid.name == "bolt") hardware = solid.id;
        if (solid.name == "intruder") blocker = solid.id;
        if (solid.name.find("plate") == std::string::npos) continue;
        const auto wall = std::find_if(initial.faces.begin(), initial.faces.end(), [&](const auto& face) {
            return face.solid_id == solid.id && face.surface_type == "cylinder";
        });
        if (wall == initial.faces.end()) return fail(__LINE__);
        faces.push_back(wall->id);
    }
    if (faces.size() != 2 || hardware.empty() || blocker.empty()) return fail(__LINE__);
    csgify::ApproximationPolicy policy;
    policy.enabled = true;
    policy.require_containment_preservation = false;
    policy.require_topology_preservation = false;
    policy.max_global_changed_volume_fraction = 1.0;
    policy.max_body_changed_volume_fraction = 1.0;
    policy.max_action_changed_volume_fraction = 1.0;
    policy.max_global_added_volume_fraction = policy.max_global_removed_volume_fraction = 1.0;
    policy.max_body_added_volume_fraction = policy.max_body_removed_volume_fraction = 1.0;
    csgify::BoreHealingRequest request{csgify::document_revision(*session, doc), faces, hardware};
    const auto blocked = csgify::heal_bores(*session, doc, request, policy, true);
    if (blocked.ok || blocked.diagnostics.empty() || blocked.diagnostics[0].shape_id != blocker
        || request.document_revision != csgify::document_revision(*session, doc)
        || csgify::document_approximation_ledger(*session, doc).cumulative_changed_volume != 0.0) {
        for (const auto& d : blocked.diagnostics) std::cerr << d.code << " " << d.message << '\n';
        return fail(__LINE__);
    }
    if (!csgify::remove_solid(*session, doc + "/" + blocker).ok) return fail(__LINE__);
    if (csgify::heal_bores(*session, doc, request, policy, true).ok) return fail(__LINE__);
    request.document_revision = csgify::document_revision(*session, doc);
    auto small_budget = policy;
    small_budget.max_global_changed_volume_fraction = 0.001;
    if (csgify::heal_bores(*session, doc, request, small_budget, true).ok) return fail(__LINE__);
    const auto result = csgify::heal_bores(*session, doc, request, policy, false);
    if (!result.ok) {
        for (const auto& d : result.diagnostics) std::cerr << d.code << " " << d.message << '\n';
        return fail(__LINE__);
    }
    constexpr double pi = 3.14159265358979323846;
    if (result.changes.size() != 3 || !result.after || result.after->cell_count != 2
        || std::abs(result.clearance_volume - 10 * pi * (4 - 1.4 * 1.4)) > 1e-6
        || request.document_revision != csgify::document_revision(*session, doc)) return fail(__LINE__);
    for (const auto& change : result.changes) {
        if (change.material_id == 9) {
            if (std::abs(change.removed_volume - pi * 1.4 * 1.4 * 10) > 1e-6) return fail(__LINE__);
        } else if ((change.material_id != 7 && change.material_id != 8)
                  || std::abs(change.added_volume - 20 * pi) > 1e-6) return fail(__LINE__);
    }
    if (!csgify::heal_bores(*session, doc, request, policy, true).ok
        || csgify::document_revision(*session, doc) != request.document_revision + 1) return fail(__LINE__);
    const auto emitted = csgify::emit_document(*session, doc, files.deck.string());
    if (!emitted.ok) {
        for (const auto& d : emitted.report.diagnostics) std::cerr << d.code << " " << d.message << '\n';
        return fail(__LINE__);
    }
    std::unique_ptr<mcnp_model_t, decltype(&mcnp_model_destroy)> parsed(
        mcnp_load(files.deck.c_str()), mcnp_model_destroy);
    if (!parsed) return fail(__LINE__);
    auto* deck = mcnp_model_system(parsed.get());
    if (alea_cell_count(deck) != 2 || alea_surface_count(deck) != 7) return fail(__LINE__);
    for (double x : {1.0, 1.17}) {
        for (const auto& [z, expected] : {std::pair{0.49, 7}, {0.51, 8}}) {
            int owners = 0;
            for (std::size_t i = 0; i < alea_cell_count(deck); ++i) {
                int material = 0;
                double density = 0.0;
                alea_node_id_t region;
                if (alea_cell_get(deck, i, nullptr, &material, &density, nullptr, nullptr, &region) != 0)
                    return fail(__LINE__);
                if (!alea_point_inside(deck, region, x, 1.0, z)) continue;
                if (material != expected || std::abs(density) != (expected == 7 ? 2.5 : 3.5))
                    return fail(__LINE__);
                ++owners;
            }
            if (owners != 1) return fail(__LINE__);
        }
    }
    if (csgify::compact_log_to_recipe(log.path, recipe.path) != 0) return fail(__LINE__);
    auto replay = csgify::reconstruct_recipe_session(replay_json.path, files.step.string(), options);
    if (replay.status != 0 || !replay.session) return fail(__LINE__);
    const auto replay_emit = csgify::emit_document(*replay.session, doc, files.deck.string());
    if (!replay_emit.ok || replay_emit.report.alea_handoff.cell_count != 2)
        return fail(__LINE__);

    if (!csgify::undo_last_mutation(*session, doc).ok
        || csgify::document_approximation_ledger(*session, doc).cumulative_changed_volume != 0.0)
        return fail(__LINE__);
    if (!csgify::remove_solid(*session, doc + "/" + hardware).ok) return fail(__LINE__);
    request.hardware_id.clear();
    request.document_revision = csgify::document_revision(*session, doc);
    const auto empty = csgify::heal_bores(*session, doc, request, policy, true);
    return empty.ok && empty.changes.size() == 2
        && std::abs(empty.clearance_volume - 40 * pi) < 1e-6;
}

} // namespace

int main(int argc, char** argv) {
    if (argc == 6 && std::string(argv[1]) == "_decomposition-worker") {
        const char* marker = std::getenv("CSGIFY_TEST_STALL_MARKER");
        if (marker && std::string(argv[2]) == "split"
            && !std::filesystem::exists(marker)) {
            std::ofstream(marker).put('1');
            std::this_thread::sleep_for(std::chrono::seconds(30));
        }
        return csgify::detail::run_decomposition_worker(argc, argv);
    }
    if (argc == 2 && std::string(argv[1]) == "--heal-bore") {
        if (test_bore_healing()) return EXIT_SUCCESS;
        std::cerr << "Host bore healing qualification failed\n";
        return EXIT_FAILURE;
    }
    constexpr double pi = 3.14159265358979323846;
    const auto outer = BRepPrimAPI_MakeCylinder(10, 20).Solid();
    const auto bore = BRepPrimAPI_MakeCylinder(5, 20).Solid();
    const auto annulus = BRepAlgoAPI_Cut(outer, bore).Shape();
    BRepBuilderAPI_MakePolygon profile;
    for (const gp_Pnt point : {gp_Pnt(5, 0, 0), gp_Pnt(10, 0, 0), gp_Pnt(10, 0, 20),
                               gp_Pnt(13, 0, 30), gp_Pnt(5, 0, 30)})
        profile.Add(point);
    profile.Close();
    const auto profiled = BRepPrimAPI_MakeRevol(BRepBuilderAPI_MakeFace(profile.Wire()).Face(),
                                                 gp::OZ()).Shape();
    const auto cone = BRepPrimAPI_MakeCone(
        gp_Ax2(gp_Pnt(15, 0, 0), gp_Dir(0, 0, 1)), 10, 5, 20).Solid();
    gp_Trsf mirror;
    mirror.SetMirror(gp_Ax2(gp::Origin(), gp::DX(), gp::DY()));
    const auto mirrored = BRepBuilderAPI_Transform(cone, mirror, true).Shape();
    const auto cap = BRepPrimAPI_MakeSphere(gp_Pnt(0, 0, 20), 10, 0, pi / 2).Solid();
    const auto shoulder = BRepAlgoAPI_Fuse(outer, cap).Shape();
    const auto torus = BRepPrimAPI_MakeTorus(
        gp_Ax2(gp_Pnt(0, 0, 10), gp_Dir(0, 0, 1)), 10, 2).Solid();
    const auto groove = BRepAlgoAPI_Cut(outer, torus).Shape();
    // The exterior of the cylinder cuts the bar in two. The end face
    // of the right fragment alone leaves the distant left lobe unbounded.
    const auto bar = BRepPrimAPI_MakeBox(gp_Pnt(-10, -1, 2), 20, 2, 4).Shape();
    const auto trimmed = BRepAlgoAPI_Cut(bar, bore).Shape();
    TopoDS_Shape right_lobe;
    for (TopExp_Explorer it(trimmed, TopAbs_SOLID); it.More(); it.Next()) {
        BRepClass3d_SolidClassifier classifier(it.Current(), gp_Pnt(8, 0, 4), 1e-7);
        if (classifier.State() == TopAbs_IN) right_lobe = it.Current();
    }
    if (right_lobe.IsNull()) return EXIT_FAILURE;

    for (const std::string unit : {"mm", "cm"}) {
        if (!round_trip(annulus, {{4.9, 0, 10}, {5.1, 0, 10}, {9.9, 0, 10},
                                  {10.1, 0, 10}}, unit, "annulus")
            || !round_trip(right_lobe, {{8, 0, 4}, {-8, 0, 4}, {4.9, 0, 4},
                                       {5.1, 0, 4}, {11, 0, 4}}, unit, "trimmed arc")
            || !round_trip(profiled, {{4.9, 0, 25}, {5.1, 0, 25}, {11.4, 0, 25},
                                     {11.6, 0, 25}, {9.9, 0, 19}}, unit, "profiled tube")
            || !round_trip(mirrored, {{-7.6, 0, 10}, {-7.4, 0, 10},
                                      {-15, 0, 19}, {15, 0, 19}}, unit, "cone")
            || !round_trip(shoulder, {{9.9, 0, 10}, {10.1, 0, 10}, {5.9, 0, 28},
                                     {6.1, 0, 28}, {0, 0, 29}}, unit, "shoulder")
            || !round_trip(groove, {{7.9, 0, 10}, {8.1, 0, 10}, {9.9, 0, 7},
                                   {10.1, 0, 7}}, unit, "groove")) {
            std::cerr << "MCNP and OCCT classification differ for " << unit << '\n';
            return EXIT_FAILURE;
        }
    }
    csgify::CadModel cylinder;
    cylinder.root = outer;
    if (csgify::decompose_solid_revolution(cylinder, "solid:1", {})
        || !cylinder.decomposed_pieces.empty()) return EXIT_FAILURE;
    if (!test_timeout(argv[0])) return EXIT_FAILURE;
    if (!test_import_repair()) {
        std::cerr << "Targeted edge repair checks failed\n";
        return EXIT_FAILURE;
    }
    if (!test_nested_multibody_occurrences()) {
        std::cerr << "Nested multi-body placement or ownership check failed\n";
        return 1;
    }
    if (!test_material_mapping()) {
        std::cerr << "STEP occurrence material mapping checks failed\n";
        return EXIT_FAILURE;
    }
    return EXIT_SUCCESS;
}
