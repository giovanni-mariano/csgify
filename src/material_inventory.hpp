#pragma once

#include "csgify/session.hpp"

#include <map>
#include <optional>
#include <ostream>
#include <utility>

namespace csgify {

// An empty circuit identifies the material total, including all circuit rows.
using InventoryKey = std::pair<int, std::string>;
using ExpectedVolumes = std::map<InventoryKey, double>;

struct InventoryRow {
    double modeled_cm3 = 0.0;
    std::optional<double> expected_cm3;
    std::map<std::string, std::size_t> assignments;
    std::size_t zero_density_bodies = 0;
};
using MaterialInventory = std::map<InventoryKey, InventoryRow>;

struct CadModel;
MaterialInventory measure_material_inventory(const CadModel& model, const ConversionOptions& options);
MaterialInventory measure_material_inventory(const Session& session, const DocumentId& document);
ExpectedVolumes read_expected_volumes(const std::string& path);
MaterialInventory compare_material_inventory(MaterialInventory measured, const ExpectedVolumes& expected);
std::string inventory_assignment_summary(const InventoryRow& row);
void write_material_inventory_csv(std::ostream& out, const MaterialInventory& inventory);

} // namespace csgify
