#pragma once

#include "csgify/engine.hpp"
#include <TopoDS_Face.hxx>
#include <TopoDS_Solid.hxx>
#include <gp_Pln.hxx>
#include <utility>

namespace csgify::detail {

// Each plane describes the retained positive half-space in CAD units.
struct CurvedCellBounds {
    std::vector<std::pair<TopoDS_Face, int>> faces;
    std::vector<gp_Pln> planes;
    bool needs_check = false;
    bool uses_fitted_face = false;
};

void record_cell_face(CurvedCellBounds& bounds, const TopoDS_Solid& solid,
                      const TopoDS_Face& face, int sense, bool exterior_quadric);

bool certify_curved_cell(const TopoDS_Solid& source, CurvedCellBounds& bounds,
                         const ConversionOptions& options, std::string& error);

} // namespace csgify::detail
