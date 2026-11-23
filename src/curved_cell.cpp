#include "curved_cell.hpp"
#include "approximation_internal.hpp"
#include "occt_boolean.hpp"
#include "decompose.hpp"

#include <BRepAdaptor_Surface.hxx>
#include <BRepAlgoAPI_Common.hxx>
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepBndLib.hxx>
#include <BRepGProp.hxx>
#include <GProp_GProps.hxx>
#include <BRepCheck_Analyzer.hxx>
#include <BRepPrimAPI_MakeBox.hxx>
#include <BRepPrimAPI_MakeCone.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <BRepPrimAPI_MakeSphere.hxx>
#include <BRepPrimAPI_MakeTorus.hxx>
#include <BRep_Builder.hxx>
#include <Bnd_Box.hxx>
#include <TopoDS_Compound.hxx>

#include <algorithm>
#include <cmath>
#include <sstream>

namespace csgify::detail {
namespace {
TopoDS_Shape clip_to_plane(const TopoDS_Shape& cell, const gp_Pln& plane,
                          const gp_Pnt& center, double span) {
    const auto normal = plane.Axis().Direction();
    const double distance = gp_Vec(plane.Location(), center).Dot(gp_Vec(normal));
    if (distance >= span) return cell;
    if (distance <= -span) return {};
    const gp_Ax2 frame(center.Translated(-distance * gp_Vec(normal)), normal);
    const auto corner = frame.Location().Translated(-span * gp_Vec(frame.XDirection())
                                                    -span * gp_Vec(frame.YDirection()));
    const auto tool = BRepPrimAPI_MakeBox(gp_Ax2(corner, normal, frame.XDirection()),
                                         2 * span, 2 * span, 2 * span).Solid();
    return binary_boolean_shape<BRepAlgoAPI_Common>("common", cell, tool);
}

// Construct the negative region of the analytic implicit function throughout
// the finite cell envelope. A GQ cone contains both nappes.
TopoDS_Shape negative_region(const BRepAdaptor_Surface& surface, const gp_Pnt& center, double span) {
    switch (surface.GetType()) {
    case GeomAbs_Cylinder: {
        const auto cylinder = surface.Cylinder();
        const auto axis = cylinder.Axis();
        const gp_Vec direction(axis.Direction());
        const double middle = gp_Vec(axis.Location(), center).Dot(direction);
        const auto base = axis.Location().Translated(direction * (middle - span));
        return BRepPrimAPI_MakeCylinder(gp_Ax2(base, axis.Direction()), cylinder.Radius(), 2 * span).Solid();
    }
    case GeomAbs_Cone: {
        const auto cone = surface.Cone();
        const auto direction = cone.Axis().Direction();
        const double tangent = std::tan(cone.SemiAngle());
        const auto apex = cone.Location().Translated(gp_Vec(direction) * (-cone.RefRadius() / tangent));
        const double middle = gp_Vec(apex, center).Dot(gp_Vec(direction));
        BRep_Builder builder;
        TopoDS_Compound nappes;
        builder.MakeCompound(nappes);
        for (const int sign : {-1, 1}) {
            const double high = sign * middle + span;
            if (high <= 0) continue;
            const double low = std::max(0.0, sign * middle - span);
            const auto axis = sign > 0 ? direction : direction.Reversed();
            const auto base = apex.Translated(gp_Vec(axis) * low);
            builder.Add(nappes, BRepPrimAPI_MakeCone(gp_Ax2(base, axis),
                std::abs(tangent) * low, std::abs(tangent) * high, high - low).Solid());
        }
        return nappes;
    }
    case GeomAbs_Sphere:
        return BRepPrimAPI_MakeSphere(surface.Sphere().Location(), surface.Sphere().Radius()).Solid();
    case GeomAbs_Torus: {
        const auto torus = surface.Torus();
        return BRepPrimAPI_MakeTorus(torus.Position().Ax2(), torus.MajorRadius(), torus.MinorRadius()).Solid();
    }
    default:
        return {};
    }
}
}

void record_cell_face(CurvedCellBounds& bounds, const TopoDS_Solid& solid,
                      const TopoDS_Face& face, int sense, bool exterior_quadric) {
    bounds.faces.emplace_back(face, sense);
    if (exterior_quadric) {
        bounds.needs_check = true;
        // Select the occupied side of a trimmed exterior arc. STEP can split
        // the arc at a seam, so a chord through its endpoints may cut the
        // actual solid. Take the support value over the whole located piece.
        const auto chord = arc_chord_plane(face);
        if (chord) {
            const BRepAdaptor_Surface support(face);
            const double u = (support.FirstUParameter() + support.LastUParameter()) / 2;
            const double v = (support.FirstVParameter() + support.LastVParameter()) / 2;
            const gp_Pnt middle = support.Value(u, v);
            gp_Dir normal = chord->Axis().Direction();
            if (gp_Vec(chord->Location(), middle).Dot(gp_Vec(normal)) < 0) normal.Reverse();
            const gp_Ax3 frame(chord->Location(), normal);
            gp_Trsf local;
            local.SetTransformation(frame);
            Bnd_Box extent;
            BRepBndLib::AddOptimal(solid.Moved(TopLoc_Location(local)), extent, false, true);
            if (!extent.IsVoid() && !extent.IsOpenZmin()) {
                const double offset = normal.XYZ().Dot(frame.Location().XYZ()) + extent.CornerMin().Z();
                bounds.planes.emplace_back(gp_Pnt(normal.XYZ() * offset), normal);
            }
        }
    }
}

bool certify_curved_cell(const TopoDS_Solid& source, CurvedCellBounds& bounds,
                         const ConversionOptions& options, std::string& error) {
    try {
        Bnd_Box box;
        BRepBndLib::AddOptimal(source, box, false, true);
        if (box.IsVoid() || box.IsOpen()) { error = "open CAD bounds"; return false; }
        const double span = std::max(1., box.CornerMin().Distance(box.CornerMax()));
        box.Enlarge(std::max(10 * options.linear_tolerance, 1e-5 * span));
        const auto low = box.CornerMin(), high = box.CornerMax();
        const gp_Pnt center((low.XYZ() + high.XYZ()) * 0.5);
        TopoDS_Shape cell = BRepPrimAPI_MakeBox(low, high).Solid();
        for (const auto& plane : bounds.planes) {
            cell = clip_to_plane(cell, plane, center, 2 * span);
            if (cell.IsNull()) { error = "could not apply arc bound"; return false; }
        }
        for (const auto& [face, sense] : bounds.faces) {
            const BRepAdaptor_Surface support(face);
            if (support.GetType() == GeomAbs_Plane) {
                const auto plane = support.Plane();
                const auto normal = plane.Axis().Direction();
                cell = clip_to_plane(cell, gp_Pln(plane.Location(), sense < 0 ? normal.Reversed() : normal),
                                     center, 2 * span);
            } else {
                const auto tool = negative_region(support, center, 2 * span);
                if (tool.IsNull()) { error = "unsupported bounded half-space"; return false; }
                cell = sense < 0 ? binary_boolean_shape<BRepAlgoAPI_Common>("common", cell, tool)
                                 : binary_boolean_shape<BRepAlgoAPI_Cut>("cut", cell, tool);
            }
            if (cell.IsNull()) { error = "could not intersect face half-spaces"; return false; }
        }
        if (!BRepCheck_Analyzer(cell).IsValid()) { error = "invalid reconstructed region"; return false; }
        const auto delta = measure_shape_approximation(source, cell, 0., 1e-12, &error);
        if (!delta.symmetric_difference_certified) return false;
        const double limit = std::min(1e-7, options.decomposition_relative_volume_tolerance);
        double volume_residual = std::abs(delta.after_volume - delta.before_volume);
        const double volume_limit = delta.before_volume * options.decomposition_relative_volume_tolerance;
        if (volume_residual > volume_limit) {
            // Fixed-order integration depends on face trimming. Compare both
            // representations again with adaptive quadrature at this scale.
            GProp_GProps before, after;
            BRepGProp::VolumeProperties(source, before, 1e-10);
            BRepGProp::VolumeProperties(cell, after, 1e-10);
            volume_residual = std::abs(std::abs(after.Mass()) - std::abs(before.Mass()));
        }
        if (!(delta.before_volume > 0) || !std::isfinite(delta.changed_volume_fraction)
            || !std::isfinite(volume_residual) || delta.changed_volume_fraction > limit
            || volume_residual > volume_limit) {
            std::ostringstream message;
            message << "excess volume " << delta.added_volume << ", missing volume " << delta.removed_volume
                    << ", volume residual " << volume_residual << " for CAD volume " << delta.before_volume;
            error = message.str();
            return false;
        }
        for (const auto& dir : {gp::DX(), gp::DY(), gp::DZ()}) {
            bounds.planes.emplace_back(low, dir);
            bounds.planes.emplace_back(high, dir.Reversed());
        }
        return true;
    } catch (const Standard_Failure& failure) {
        error = failure.GetMessageString() ? failure.GetMessageString() : "OCCT Boolean failed";
        return false;
    }
}
} // namespace csgify::detail
