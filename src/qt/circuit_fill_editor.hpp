#pragma once

#include "csgify/session.hpp"

#include <QWidget>
#include <functional>

class QComboBox;
class QDoubleSpinBox;
class QLineEdit;
class QTableWidget;

namespace csgify {

class CircuitFillEditor final : public QWidget {
public:
    CircuitFillEditor(const std::vector<const AnalyzedSolid*>& hosts, const ConversionReport& report,
                      std::function<void()> edited, QWidget* parent);
    MediumFillMode fillMode() const;
    QString configure(MediumGenerationRequest& request) const;

private:
    struct Port {
        std::string host;
        QString label;
        MediumPortDecision decision;
        int peer = -1;
    };
    void assign(MediumPortDisposition disposition);
    void clearLink(int row);
    void refreshBoundaries();
    std::vector<Port> ports_;
    std::function<void()> edited_;
    QTableWidget* table_;
    QLineEdit* name_;
    QComboBox* mode_;
    QDoubleSpinBox* fraction_;
    QComboBox* gas_;
};

} // namespace csgify
