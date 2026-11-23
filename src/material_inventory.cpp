#include "material_inventory.hpp"

#include "engine_internal.hpp"
#include "json_parser.hpp"

#include <BRepGProp.hxx>
#include <Standard_Failure.hxx>
#include <TopExp_Explorer.hxx>

#include <cmath>
#include <iomanip>
#include <limits>
#include <set>
#include <sstream>
#include <stdexcept>

namespace csgify {
namespace {

double volume_of(const TopoDS_Shape& shape, const std::string& id) {
    if (shape.IsNull()) throw std::runtime_error("missing geometry for " + id);
    GProp_GProps props;
    BRepGProp::VolumeProperties(shape, props);
    return std::abs(props.Mass());
}

void csv_text(std::ostream& out, const std::string& text) {
    out << '"';
    for (char ch : text) {
        if (ch == '"') out << '"';
        out << ch;
    }
    out << '"';
}

} // namespace

MaterialInventory measure_material_inventory(const CadModel& model, const ConversionOptions& options) {
    if (!model.loaded()) throw std::runtime_error("material inventory requires a loaded document");
    for (const auto& diagnostic : model.diagnostics)
        if (diagnostic.severity == DiagnosticSeverity::error)
            throw std::runtime_error(diagnostic.code + ": " + diagnostic.message);
    const double scale = std::pow(model.length_unit_to_mm / 10.0, 3);
    if (!std::isfinite(scale) || scale <= 0.0)
        throw std::runtime_error("invalid CAD volume scale");
    MaterialInventory measured;
    bool domain_found = false;
    auto add = [&](const std::string& id, double volume, int material, double density,
                   const std::string& source, const std::string& circuit = {}) {
        if (id == options.mcnp_domain_id) {
            domain_found = true;
            return;
        }
        const double cm3 = volume * scale;
        if (!std::isfinite(cm3) || cm3 <= 0.0)
            throw std::runtime_error("unmeasurable active body " + id);
        auto record = [&](const std::string& group) {
            auto& row = measured[{material, group}];
            row.modeled_cm3 += cm3;
            if (!std::isfinite(row.modeled_cm3)) throw std::runtime_error("material volume overflow");
            ++row.assignments[source];
            if (material > 0 && density == 0.0) ++row.zero_density_bodies;
        };
        record({});
        if (!circuit.empty()) record(circuit);
    };
    auto add_source = [&](const std::string& id, double volume, const std::string& source_id) {
        const auto* mapped = detail::mapped_source_material(model, source_id);
        add(id, volume, mapped ? mapped->mapped_material_id : options.default_material_id,
            mapped ? mapped->mapped_density : options.default_density,
            mapped ? "STEP material map" : "Document default");
    };

    try {
        const std::set<std::string> removed(model.removed_solid_ids.begin(), model.removed_solid_ids.end());
        std::size_t index = 0;
        for (TopExp_Explorer it(model.root, TopAbs_SOLID); it.More(); it.Next()) {
            const auto id = detail::solid_id(++index);
            if (!removed.count(id)) add_source(id, volume_of(it.Current(), id), id);
        }
        for (const auto& piece : model.decomposed_pieces)
            if (piece.active) add_source(piece.id, piece.volume, piece.source_solid_id);
        for (const auto& body : model.cad_boolean_bodies) {
            if (!body.active || !body.emit_as_cell) continue;
            const auto volume = volume_of(body.materialized_solid, body.id);
            if (body.material_id <= 0) add_source(body.id, volume, body.source_solid_id);
            else add(body.id, volume, body.material_id, body.density,
                     body.request_id.empty() ? "Body assignment" : "Generated medium", body.request_id);
        }
        for (const auto& body : model.synthetic_bodies) {
            if (!body.emit_as_cell) continue;
            const auto volume = volume_of(detail::build_synthetic_shape(model, body), body.id);
            const bool medium = body.role == "contained_medium";
            add(body.id, volume, body.material_id, body.density,
                medium ? "Generated medium" : body.uses_default_material ? "Document default" : "Body assignment",
                body.request_id);
        }
    } catch (const Standard_Failure& failure) {
        throw std::runtime_error(std::string("material volume measurement failed: ") + failure.what());
    }
    if (!options.mcnp_domain_id.empty() && !domain_found)
        throw std::runtime_error("configured domain body is missing from the active model");
    return measured;
}

ExpectedVolumes read_expected_volumes(const std::string& path) {
    const auto root = load_json_file(path);
    if (root->kind != JsonKind::array)
        throw std::runtime_error("expected volumes must be a JSON array");
    ExpectedVolumes expected;
    for (const auto& row : root->arr) {
        const auto* material = row->get("material");
        const auto* volume = row->get("expected_cm3");
        const auto* circuit = row->get("circuit");
        if (!material || material->kind != JsonKind::number || !(material->num >= 0)
            || material->num > std::numeric_limits<int>::max() || std::floor(material->num) != material->num
            || !volume || volume->kind != JsonKind::number || !std::isfinite(volume->num) || volume->num < 0
            || (circuit && (circuit->kind != JsonKind::string || circuit->str.empty())))
            throw std::runtime_error("invalid material, circuit or expected_cm3 in expected volumes");
        for (const auto& field : row->obj)
            if (field.first != "material" && field.first != "circuit" && field.first != "expected_cm3")
                throw std::runtime_error("unknown expected-volume field: " + field.first);
        const InventoryKey key{static_cast<int>(material->num), circuit ? circuit->str : ""};
        if (!expected.emplace(key, volume->num).second)
            throw std::runtime_error("duplicate material and circuit in expected volumes");
    }
    return expected;
}

MaterialInventory compare_material_inventory(MaterialInventory measured, const ExpectedVolumes& expected) {
    for (const auto& entry : expected)
        measured[entry.first].expected_cm3 = entry.second;
    return measured;
}

std::string inventory_assignment_summary(const InventoryRow& row) {
    if (row.assignments.empty()) return "Missing from model";
    std::ostringstream out;
    for (auto it = row.assignments.begin(); it != row.assignments.end(); ++it) {
        if (it != row.assignments.begin()) out << ", ";
        out << it->first << " (" << it->second << ')';
    }
    return out.str();
}

void write_material_inventory_csv(std::ostream& out, const MaterialInventory& inventory) {
    out << "material,circuit,modeled_cm3,expected_cm3,difference_cm3,assignment_source,zero_density_bodies\n";
    out << std::setprecision(17);
    for (const auto& [key, row] : inventory) {
        out << key.first << ',';
        csv_text(out, key.second);
        out << ',' << row.modeled_cm3 << ',';
        if (row.expected_cm3) out << *row.expected_cm3;
        out << ',';
        if (row.expected_cm3) out << row.modeled_cm3 - *row.expected_cm3;
        out << ',';
        csv_text(out, inventory_assignment_summary(row));
        out << ',' << row.zero_density_bodies << '\n';
    }
}

} // namespace csgify
