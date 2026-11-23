#pragma once

#include "csgify/session.hpp"

#include <functional>

class QWidget;

namespace csgify {

// Return the operator's certified selection. Previewing never edits the session.
bool review_bore_fill(QWidget* parent, Session& session, const DocumentId& document,
                      const std::vector<const AnalyzedSolid*>& hosts, const ConversionReport& report,
                      MediumGenerationRequest& request, std::optional<NewFluidMaterial>& fluid,
                      const std::function<void(const MediumGenerationProposal*)>& show_preview);

} // namespace csgify
