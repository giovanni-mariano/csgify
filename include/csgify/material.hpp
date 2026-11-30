#pragma once

#include "csgify/metadata.hpp"

#include <string>
#include <string_view>

namespace csgify {

using MaterialId = std::string;

enum class MaterialPhase {
    solid,
    liquid,
    gas,
    vacuum,
    unknown,
};

struct MaterialDefinition {
    MaterialId id;
    MetadataId metadata_id = kInvalidMetadataId;
    MaterialPhase phase = MaterialPhase::unknown;
    double density = 0.0;
    StringId density_unit = kInvalidStringId;
    StringId composition_reference = kInvalidStringId;
};

// Positive numeric suffix used by the transport deck, or zero for an invalid ID.
int transport_material_number(const MaterialDefinition& material);

const char* material_phase_name(MaterialPhase phase);
MaterialPhase material_phase_from_name(std::string_view name);

} // namespace csgify
