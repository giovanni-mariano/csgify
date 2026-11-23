#pragma once

namespace csgify {

// Sample placed STEP solids against the positive-material cells of a flat
// csgify geometry deck. Reports occupancy and multiplicity in millimetres.
bool check_assembly_deck(const char* step, const char* deck);

} // namespace csgify
