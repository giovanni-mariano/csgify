#include "geometry_readback.hpp"

#include <alea_mcnp.h>
#include <BRepBndLib.hxx>
#include <BRepClass3d_SolidClassifier.hxx>
#include <Bnd_Box.hxx>
#include <STEPControl_Reader.hxx>
#include <TopExp_Explorer.hxx>

#include <algorithm>
#include <iostream>
#include <memory>
#include <random>
#include <vector>

namespace csgify {

// Compare the union and multiplicity in a material-geometry deck with an
// independent STEP transfer at its original placement. MCNP uses cm and the
// default OCCT transfer uses mm. Domain and graveyard cells are excluded.
bool check_assembly_deck(const char* step, const char* deck) {
    STEPControl_Reader reader;
    if (reader.ReadFile(step) != IFSelect_RetDone) {
        std::cerr << "Could not read STEP file " << step << '\n';
        return false;
    }
    reader.SetSystemLengthUnit(1.0);
    if (reader.TransferRoots() == 0) {
        std::cerr << "STEP import returned no roots\n";
        return false;
    }
    std::unique_ptr<mcnp_model_t, decltype(&mcnp_model_destroy)> parsed(mcnp_load(deck), mcnp_model_destroy);
    if (!parsed) {
        std::cerr << "Could not read MCNP deck " << deck << '\n';
        return false;
    }
    const auto system = mcnp_model_system(parsed.get());
    std::vector<alea_node_id_t> regions;
    for (std::size_t i = 0; i < alea_cell_count(system); ++i) {
        alea_node_id_t region;
        int material;
        if (alea_cell_get(system, i, nullptr, &material, nullptr, nullptr, nullptr, &region) != 0)
            return false;
        if (material > 0) regions.push_back(region);
    }
    struct Body {
        Bnd_Box bounds;
        std::unique_ptr<BRepClass3d_SolidClassifier> classifier;
        bool sampled = false;
    };
    std::vector<Body> bodies;
    for (TopExp_Explorer it(reader.OneShape(), TopAbs_SOLID); it.More(); it.Next()) {
        Body body;
        BRepBndLib::Add(it.Current(), body.bounds);
        if (body.bounds.IsVoid() || body.bounds.IsOpen()) return false;
        body.classifier = std::make_unique<BRepClass3d_SolidClassifier>(it.Current());
        bodies.push_back(std::move(body));
    }
    if (bodies.empty() || regions.empty()) {
        std::cerr << "The comparison requires CAD solids and positive-material MCNP cells\n";
        return false;
    }
    std::mt19937 rng(20522);
    std::uniform_real_distribution<double> fraction(-0.05, 1.05);
    std::size_t probes = 0, inside = 0, ambiguous = 0, mismatches = 0;
    for (const auto& body : bodies) {
        const auto low = body.bounds.CornerMin(), high = body.bounds.CornerMax();
        for (unsigned i = 0; i < 8192; ++i) {
            const double z = low.Z() + (high.Z() - low.Z()) * fraction(rng);
            const double y = low.Y() + (high.Y() - low.Y()) * fraction(rng);
            const double x = low.X() + (high.X() - low.X()) * fraction(rng);
            const gp_Pnt point(x, y, z);
            bool boundary = false;
            std::size_t cad_count = 0, cell_count = 0;
            for (auto& candidate : bodies) {
                if (candidate.bounds.IsOut(point)) continue;
                candidate.classifier->Perform(point, 1e-7);
                const auto state = candidate.classifier->State();
                if (state == TopAbs_IN) {
                    ++cad_count;
                    candidate.sampled = true;
                } else if (state != TopAbs_OUT) boundary = true;
            }
            if (boundary) { ++ambiguous; continue; }
            for (const auto region : regions)
                if (alea_point_inside(system, region, x / 10., y / 10., z / 10.)) ++cell_count;
            ++probes;
            if (cad_count) ++inside;
            if (cad_count != cell_count || cad_count > 1) {
                if (mismatches == 0)
                    std::cerr << "First mismatch at (" << x << ", " << y << ", " << z
                              << ") mm, CAD bodies " << cad_count << ", MCNP cells " << cell_count << '\n';
                ++mismatches;
            }
        }
    }
    const auto sampled = std::count_if(bodies.begin(), bodies.end(),
                                       [](const Body& body) { return body.sampled; });
    std::cout << "CAD solids=" << bodies.size() << " cells=" << regions.size()
              << " surfaces=" << alea_surface_count(system) << " probes=" << probes
              << " inside=" << inside << " outside=" << probes - inside << " bodies_hit=" << sampled
              << " ambiguous=" << ambiguous << " mismatches=" << mismatches << '\n';
    return mismatches == 0 && inside < probes && static_cast<std::size_t>(sampled) == bodies.size();
}

} // namespace csgify
