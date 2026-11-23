#pragma once

#include <cstddef>

#include <TopoDS_Solid.hxx>
#include <gp_Cylinder.hxx>

namespace csgify::detail {

struct HealedBore {
    TopoDS_Solid host;
    TopoDS_Solid fill;
    gp_Cylinder cylinder;
};

// The face index is the one-based exploration index used by the CAD report.
HealedBore heal_through_bore(const TopoDS_Solid& host, std::size_t face_index,
                            double tolerance);
bool same_bore_axis(const gp_Cylinder& a, const gp_Cylinder& b, double tolerance);
double solid_intersection_volume(const TopoDS_Shape& a, const TopoDS_Shape& b);

} // namespace csgify::detail
