#include "host_heal.hpp"
#include "occt_boolean.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include <BRepAdaptor_Curve.hxx>
#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Fuse.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepClass_FaceClassifier.hxx>
#include <BRepGProp.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <GProp_GProps.hxx>
#include <ShapeUpgrade_UnifySameDomain.hxx>
#include <TopExp.hxx>
#include <TopExp_Explorer.hxx>
#include <TopTools_IndexedDataMapOfShapeListOfShape.hxx>
#include <TopTools_IndexedMapOfShape.hxx>
#include <gp_Lin.hxx>
#include <TopoDS.hxx>

namespace csgify::detail {
namespace {

constexpr double pi = 3.14159265358979323846;

double axial_position(const gp_Ax1& axis, const gp_Pnt& p) {
    return gp_Vec(axis.Location(), p).Dot(gp_Vec(axis.Direction()));
}

double volume(const TopoDS_Shape& shape) {
    GProp_GProps props;
    BRepGProp::VolumeProperties(shape, props);
    return std::abs(props.Mass());
}

bool matching_wall(const BRepAdaptor_Surface& face, const gp_Cylinder& seed, double tol) {
    return face.GetType() == GeomAbs_Cylinder
        && std::abs(face.Cylinder().Radius() - seed.Radius()) <= tol
        && same_bore_axis(face.Cylinder(), seed, tol);
}

} // namespace

bool same_bore_axis(const gp_Cylinder& a, const gp_Cylinder& b, double tolerance) {
    return a.Axis().IsParallel(b.Axis(), 1e-8)
        && gp_Lin(a.Axis()).Distance(b.Location()) <= tolerance;
}

double solid_intersection_volume(const TopoDS_Shape& a, const TopoDS_Shape& b) {
    const auto common = binary_boolean_shape<BRepAlgoAPI_Common>("common", a, b);
    return common.IsNull() ? std::numeric_limits<double>::quiet_NaN() : volume(common);
}

HealedBore heal_through_bore(const TopoDS_Solid& host, std::size_t face_index,
                            double tolerance) {
    TopExp_Explorer faces(host, TopAbs_FACE);
    for (std::size_t index = 1; faces.More() && index < face_index; ++index) faces.Next();
    if (!faces.More()) return {};
    const auto seed = TopoDS::Face(faces.Current());
    const BRepAdaptor_Surface surface(seed);
    if (surface.GetType() != GeomAbs_Cylinder) return {};
    const gp_Cylinder cylinder = surface.Cylinder();
    const gp_Ax1 axis = cylinder.Axis();
    const double radius = cylinder.Radius();
    const double tol = std::max(tolerance, 1e-7);

    TopTools_IndexedDataMapOfShapeListOfShape adjacent;
    TopExp::MapShapesAndUniqueAncestors(host, TopAbs_EDGE, TopAbs_FACE, adjacent);
    TopTools_IndexedMapOfShape wall_faces;
    wall_faces.Add(seed);
    for (int index = 1; index <= wall_faces.Extent(); ++index) {
        for (TopExp_Explorer edges(wall_faces(index), TopAbs_EDGE); edges.More(); edges.Next()) {
            for (const auto& neighbor : adjacent.FindFromKey(edges.Current())) {
                if (matching_wall(BRepAdaptor_Surface(TopoDS::Face(neighbor)), cylinder, tol))
                    wall_faces.Add(neighbor);
            }
        }
    }

    // A full cylindrical bore has two complete, planar circular rims. Seam
    // edges and edges between imported patches are internal to the wall.
    struct Rim { double z; double length; };
    std::vector<Rim> rims;
    double wall_area = 0.0;
    TopTools_IndexedMapOfShape seen_edges;
    for (int index = 1; index <= wall_faces.Extent(); ++index) {
        const auto wall = TopoDS::Face(wall_faces(index));
        GProp_GProps area;
        BRepGProp::SurfaceProperties(wall, area);
        wall_area += area.Mass();
        for (TopExp_Explorer edges(wall, TopAbs_EDGE); edges.More(); edges.Next()) {
            const auto edge = TopoDS::Edge(edges.Current());
            if (seen_edges.Contains(edge)) continue;
            seen_edges.Add(edge);
            for (const auto& neighbor : adjacent.FindFromKey(edge)) {
                if (wall_faces.Contains(neighbor)) continue;
                const BRepAdaptor_Surface end(TopoDS::Face(neighbor));
                const BRepAdaptor_Curve curve(edge);
                if (end.GetType() != GeomAbs_Plane || curve.GetType() != GeomAbs_Circle
                    || !end.Plane().Axis().IsParallel(axis, 1e-8)
                    || !curve.Circle().Axis().IsParallel(axis, 1e-8)
                    || gp_Lin(axis).Distance(curve.Circle().Location()) > tol
                    || std::abs(curve.Circle().Radius() - radius) > tol) return {};
                // A planar disk closing the bore is the bottom of a blind
                // hole. A through-hole rim bounds an opening in the plane.
                const BRepClass_FaceClassifier opening(TopoDS::Face(neighbor),
                                                       curve.Circle().Location(), tol);
                if (opening.State() != TopAbs_OUT) return {};
                const double z = axial_position(axis, curve.Circle().Location());
                const double length = radius * (curve.LastParameter() - curve.FirstParameter());
                const auto rim = std::find_if(rims.begin(), rims.end(), [&](const Rim& r) {
                    return std::abs(r.z - z) <= tol;
                });
                if (rim == rims.end()) rims.push_back({z, length});
                else rim->length += length;
            }
        }
    }
    if (rims.size() != 2) return {};
    const double low = std::min(rims[0].z, rims[1].z);
    const double length = std::abs(rims[0].z - rims[1].z);
    const double perimeter = 2 * pi * radius;
    if (length <= tol || radius <= tol
        || std::abs(rims[0].length - perimeter) > 8 * tol
        || std::abs(rims[1].length - perimeter) > 8 * tol
        || std::abs(wall_area - perimeter * length) > 8 * tol * (length + perimeter)) return {};

    const gp_Pnt base = axis.Location().Translated(gp_Vec(axis.Direction()) * low);
    const auto fill = BRepPrimAPI_MakeCylinder(gp_Ax2(base, axis.Direction()), radius, length).Solid();
    const double fill_volume = pi * radius * radius * length;
    const double volume_tolerance = std::max(1e-10, fill_volume * 1e-8);
    if (!(solid_intersection_volume(host, fill) <= volume_tolerance)) return {};
    const auto fused = binary_boolean_shape<BRepAlgoAPI_Fuse>("fuse", host, fill);
    if (fused.IsNull()) return {};
    ShapeUpgrade_UnifySameDomain unify(fused, true, true, false);
    unify.SetSafeInputMode(true);
    unify.Build();
    TopExp_Explorer solids(unify.Shape(), TopAbs_SOLID);
    if (!solids.More()) return {};
    const auto healed = TopoDS::Solid(solids.Current());
    solids.Next();
    if (solids.More() || !BRepCheck_Analyzer(healed).IsValid()
        || !(std::abs(solid_intersection_volume(healed, fill) - fill_volume) <= volume_tolerance)
        || !(std::abs(solid_intersection_volume(healed, host) - volume(host)) <= volume_tolerance)
        || std::abs(volume(healed) - volume(host) - fill_volume) > volume_tolerance) return {};
    return {healed, fill, cylinder};
}

} // namespace csgify::detail
