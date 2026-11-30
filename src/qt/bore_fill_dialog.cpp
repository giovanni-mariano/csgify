#include "bore_fill_dialog.hpp"
#include "circuit_fill_editor.hpp"

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <limits>
#include <set>

namespace csgify {
namespace {

// An axial section in the pipe's own coordinate system remains legible even
// when nearby CAD or an opaque wall occludes the bore in the native viewport.
class BoreSection final : public QWidget {
public:
    explicit BoreSection(const PipeAnnulusTopology& pipe, QWidget* parent)
        : QWidget(parent), pipe_(pipe) {
        setMinimumSize(320, 135);
        setAccessibleName(tr("Axial section with the pipe wall, fill and both end caps"));
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        const double left = 46, right = width() - 46;
        const double middle = height() / 2.0;
        const double top_outer = pipe_.conical ? pipe_.top_outer_radius : pipe_.outer_radius;
        const double top_inner = pipe_.conical ? pipe_.top_inner_radius : pipe_.inner_radius;
        const double scale = (middle - 25) / std::max(pipe_.outer_radius, top_outer);
        auto draw_band = [&](double start_radius, double end_radius, QColor color) {
            p.setBrush(color);
            p.setPen(Qt::NoPen);
            p.drawPolygon(QPolygonF{{left, middle - start_radius * scale},
                {right, middle - end_radius * scale}, {right, middle + end_radius * scale},
                {left, middle + start_radius * scale}});
        };
        draw_band(pipe_.outer_radius, top_outer, QColor("#626e79"));
        draw_band(pipe_.inner_radius, top_inner, QColor("#8ddbe2"));
        p.setPen(QPen(QColor("#11687b"), 2));
        for (const auto x : {left, right}) {
            p.drawLine(QPointF(x, 20), QPointF(x, height() - 15));
        }
        p.drawText(QRectF(left - 42, 0, 84, 19), Qt::AlignCenter, tr("Cap 1"));
        p.drawText(QRectF(right - 42, 0, 84, 19), Qt::AlignCenter, tr("Cap 2"));
    }

private:
    PipeAnnulusTopology pipe_;
};

} // namespace

bool review_bore_fill(QWidget* parent, Session& session, const DocumentId& document,
                      const std::vector<const AnalyzedSolid*>& hosts, const ConversionReport& report,
                      MediumGenerationRequest& request, std::optional<NewFluidMaterial>& fluid,
                      const std::function<void(const MediumGenerationProposal*)>& show_preview) {
    if (hosts.empty()) return false;
    const auto revision = document_revision(session, document);
    const auto& host = *hosts.front();
    const bool network = hosts.size() > 1;
    const QString unit = QString::fromStdString(report.length_unit);
    QDialog dialog(parent);
    dialog.setWindowTitle(network ? QObject::tr("Fill circuit") : QObject::tr("Fill bore"));
    if (network) dialog.resize(760, 620);
    auto* layout = new QVBoxLayout(&dialog);
    const auto pipe = host.topology.pipe_annulus;
    std::vector<std::string> host_ids;
    for (const auto* segment : hosts) host_ids.push_back(segment->component_instance_id);
    std::set<std::string> used_request_ids;
    for (const auto& region : report.derived_regions) used_request_ids.insert(region.request_id);
    for (const auto& previous : report.medium_requests) used_request_ids.insert(previous.id);
    auto* caption = new QLabel(network ? QObject::tr("%1 selected pipe segments").arg(hosts.size()) : QObject::tr("Full bore of %1").arg(
        QString::fromStdString(host.name.empty() ? host.id : host.name)), &dialog);
    caption->setTextFormat(Qt::PlainText);
    layout->addWidget(caption);
    auto* form = new QFormLayout();
    layout->addLayout(form);
    auto* materials = new QComboBox(&dialog);
    materials->setObjectName(QStringLiteral("boreFillMaterial"));
    std::set<int> reserved;
    for (const auto& m : report.materials) {
        const int number = transport_material_number(m);
        if (number > 0) reserved.insert(number);
    }
    form->addRow(QObject::tr("Material"), materials);
    auto* material_number = new QSpinBox(&dialog);
    material_number->setRange(1, std::numeric_limits<int>::max());
    int unused = 1;
    while (reserved.count(unused) && unused < material_number->maximum()) ++unused;
    material_number->setValue(unused);
    form->addRow(QObject::tr("MCNP material number"), material_number);
    auto* density = new QLineEdit(&dialog);
    density->setObjectName(QStringLiteral("boreMassDensity"));
    form->addRow(QObject::tr("Mass density (g/cm³)"), density);

    BoreSection* section = nullptr;
    CircuitFillEditor* circuit = nullptr;
    std::function<void()> invalidate;
    if (network) {
        circuit = new CircuitFillEditor(hosts, report, [&] { invalidate(); }, &dialog);
        layout->addWidget(circuit, 1);
    } else {
        section = new BoreSection(pipe, &dialog);
        layout->addWidget(section);
        section->hide();
    }
    auto* evidence = new QLabel(&dialog);
    evidence->setTextFormat(Qt::PlainText);
    evidence->setWordWrap(true);
    layout->addWidget(evidence);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, &dialog);
    auto* preview = buttons->addButton(QObject::tr("Preview fill"), QDialogButtonBox::ActionRole);
    auto* apply = buttons->addButton(QObject::tr("Apply fill"), QDialogButtonBox::AcceptRole);
    preview->setObjectName(QStringLiteral("previewBoreFill"));
    apply->setObjectName(QStringLiteral("applyBoreFill"));
    layout->addWidget(buttons);
    std::optional<MediumFillMode> listed_mode;
    invalidate = [&]() {
        const auto mode = circuit ? circuit->fillMode() : MediumFillMode::full;
        if (listed_mode != mode) {
            const QSignalBlocker blocker(materials);
            const auto selected = materials->currentData();
            materials->clear();
            for (const auto& material : report.materials) {
                if (transport_material_number(material) <= 0 || !std::isfinite(material.density)
                    || material.density == 0.0
                    || (mode == MediumFillMode::level && material.phase != MaterialPhase::liquid)) continue;
                const auto id = QString::fromStdString(material.id);
                const auto units = material.density < 0 ? QObject::tr("g/cm³") : QObject::tr("atoms/barn·cm");
                materials->addItem(QObject::tr("%1 · %2 %3")
                    .arg(id, QString::number(std::abs(material.density), 'g', 10), units), id);
            }
            materials->addItem(QObject::tr("New material…"));
            if (listed_mode) {
                const int index = selected.isValid() ? materials->findData(selected) : -1;
                materials->setCurrentIndex(index >= 0 ? index : materials->count() - 1);
            }
            listed_mode = mode;
        }
        const bool create = !materials->currentData().isValid();
        form->setRowVisible(material_number, create);
        form->setRowVisible(density, create);
        if (apply->isEnabled()) show_preview(nullptr);
        apply->setEnabled(false);
        if (section) section->hide();
        evidence->setText(network ? QObject::tr("Preview the circuit to check connectivity and volumes.") : QObject::tr("The fill will stop at the two pipe ends. Preview to check its volume and clearance."));
    };
    QObject::connect(materials, &QComboBox::currentIndexChanged, &dialog, invalidate);
    QObject::connect(material_number, &QSpinBox::valueChanged, &dialog, invalidate);
    QObject::connect(density, &QLineEdit::textChanged, &dialog, invalidate);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(preview, &QPushButton::clicked, &dialog, [&]() {
        invalidate();
        if (document_revision(session, document) != revision) {
            evidence->setText(QObject::tr("Geometry changed. Reopen the fill editor for this revision."));
            return;
        }
        fluid.reset();
        request = {};
        request.id = "medium:bore:" + host_ids.front();
        request.host_component_ids = host_ids;
        request.material_id = materials->currentData().toString().toStdString();
        if (circuit) {
            QString error = circuit->configure(request);
            if (used_request_ids.count(request.id)) error = QObject::tr("This circuit ID is already in use.");
            if (!error.isEmpty()) {
                evidence->setText(error);
                return;
            }
        } else {
            for (const auto& port : pipe.ports)
                request.ports.push_back({port.id, MediumPortDisposition::cap_here});
        }
        if (!materials->currentData().isValid()) {
            bool valid = false;
            const double mass_density = density->text().trimmed().toDouble(&valid);
            if (!valid || !std::isfinite(mass_density) || mass_density <= 0.0) {
                evidence->setText(QObject::tr("Enter a positive mass density in g/cm³."));
                return;
            }
            request.material_id = "material:" + std::to_string(material_number->value());
            const auto phase = request.fill_mode == MediumFillMode::level
                ? MaterialPhase::liquid : MaterialPhase::unknown;
            fluid = NewFluidMaterial{phase, mass_density};
        }
        const auto result = propose_contained_medium(session, document, request, ReportIdMode::local, fluid);
        if (!result.ok) {
            evidence->setText(result.diagnostics.empty() ? QObject::tr("The bore fill could not be certified.")
                : QString::fromStdString(result.diagnostics.front().message));
            return;
        }
        if (network) {
            const auto& cert = result.certificate;
            QString summary = QObject::tr("Green rings mark connections. Amber rings mark circuit boundaries.\n"
                "%1 segments · %2 connections · %3 circuit\n"
                "Total %4 %5³")
                .arg(cert.network_segment_count).arg(cert.network_connection_count)
                .arg(cert.network_connected_component_count).arg(cert.generated_volume, 0, 'g', 9)
                .arg(unit);
            if (request.fill_mode == MediumFillMode::level) {
                summary += QObject::tr("\nLiquid %1 %3³ · gas space %2 %3³\nViewport shows the full lumen. Gas space is %4.")
                    .arg(cert.liquid_volume, 0, 'g', 9).arg(cert.gas_volume, 0, 'g', 9).arg(unit)
                    .arg(request.complement_material_id.empty() ? QObject::tr("unassigned")
                        : QString::fromStdString(request.complement_material_id));
            }
            evidence->setText(summary);
        } else {
            QString summary = QObject::tr("Axial section · grey wall, blue fill\n%1 · certified volume %2 %3³")
                .arg(QString::fromStdString(request.material_id),
                     QString::number(result.certificate.generated_volume, 'g', 9), unit);
            for (std::size_t i = 0; i < pipe.ports.size(); ++i) {
                const Vec3& p = pipe.ports[i].center;
                summary += QObject::tr("\nCap %1 centre (%2, %3, %4) %5")
                    .arg(i + 1).arg(p.x).arg(p.y).arg(p.z).arg(unit);
            }
            evidence->setText(summary);
            section->show();
        }
        show_preview(&result);
        apply->setEnabled(true);
    });
    invalidate();
    const bool accepted = dialog.exec() == QDialog::Accepted && apply->isEnabled();
    if (apply->isEnabled()) show_preview(nullptr);
    return accepted;
}

} // namespace csgify
