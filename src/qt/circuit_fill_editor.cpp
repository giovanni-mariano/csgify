#include "circuit_fill_editor.hpp"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>
#include <cmath>

namespace csgify {

CircuitFillEditor::CircuitFillEditor(const std::vector<const AnalyzedSolid*>& hosts,
        const ConversionReport& report, std::function<void()> edited, QWidget* parent)
    : QWidget(parent), edited_(std::move(edited)) {
    auto* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto* form = new QFormLayout;
    layout->addLayout(form);
    name_ = new QLineEdit(this);
    name_->setObjectName("circuitId");
    name_->setPlaceholderText(tr("e.g. primary-cooling"));
    form->addRow(tr("Circuit ID"), name_);
    mode_ = new QComboBox(this);
    mode_->addItems({tr("Full bore"), tr("Partial liquid fill (gravity −Z)")});
    mode_->setObjectName("circuitFillMode");
    form->addRow(tr("Fill"), mode_);
    fraction_ = new QDoubleSpinBox(this);
    fraction_->setRange(0.01, 99.99);
    fraction_->setValue(50.0);
    fraction_->setSuffix(" %");
    form->addRow(tr("Liquid volume"), fraction_);
    gas_ = new QComboBox(this);
    gas_->setObjectName("circuitGasMaterial");
    gas_->addItem(tr("Leave gas space unassigned"));
    for (const auto& material : report.materials) {
        if (material.phase == MaterialPhase::gas && transport_material_number(material) > 0
            && std::isfinite(material.density) && material.density != 0)
            gas_->addItem(QString::fromStdString(material.id), QString::fromStdString(material.id));
    }
    form->addRow(tr("Gas space"), gas_);
    form->setRowVisible(gas_, false);
    form->setRowVisible(fraction_, false);
    connect(name_, &QLineEdit::textChanged, this, [this] { edited_(); });
    connect(gas_, &QComboBox::currentIndexChanged, this, [this] { edited_(); });
    connect(fraction_, &QDoubleSpinBox::valueChanged, this, [this] { edited_(); });
    connect(mode_, &QComboBox::currentIndexChanged, this, [this, form](int mode) {
        form->setRowVisible(fraction_, mode == 1);
        form->setRowVisible(gas_, mode == 1);
        edited_();
    });

    layout->addWidget(new QLabel(tr("Select two ports to connect, or select free ends to set their boundary."), this));
    table_ = new QTableWidget(this);
    table_->setObjectName("circuitPorts");
    table_->setColumnCount(4);
    const auto unit = QString::fromStdString(report.length_unit);
    table_->setHorizontalHeaderLabels({tr("Pipe / port"), tr("Centre (%1)").arg(unit),
                                       tr("Bore radius (%1)").arg(unit), tr("Boundary")});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->verticalHeader()->hide();
    table_->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    for (const auto* host : hosts) {
        for (const auto& point : host->topology.pipe_annulus.ports) {
            int row = table_->rowCount();
            table_->insertRow(row);
            auto label = QString::fromStdString(host->id + " / " + point.id);
            auto id = host->component_instance_id + "/" + point.id;
            ports_.push_back({host->component_instance_id, label, {id}, -1});
            auto* label_item = new QTableWidgetItem(label);
            label_item->setToolTip(QString::fromStdString(host->name + "\n" + id));
            table_->setItem(row, 0, label_item);
            const auto& c = point.center;
            table_->setItem(row, 1, new QTableWidgetItem(QString("%1, %2, %3")
                .arg(c.x, 0, 'g', 10).arg(c.y, 0, 'g', 10).arg(c.z, 0, 'g', 10)));
            table_->setItem(row, 2, new QTableWidgetItem(QString::number(point.radius, 'g', 10)));
            table_->setItem(row, 3, new QTableWidgetItem);
        }
    }
    layout->addWidget(table_);
    refreshBoundaries();
    auto* actions = new QHBoxLayout;
    layout->addLayout(actions);
    auto button = [&](const QString& text, MediumPortDisposition action, const char* object_name) {
        auto* b = new QPushButton(text, this);
        b->setObjectName(object_name);
        b->setAutoDefault(false);
        actions->addWidget(b);
        connect(b, &QPushButton::clicked, this, [this, action] { assign(action); });
        connect(table_, &QTableWidget::itemSelectionChanged, b, [this, action, b] {
            const auto rows = table_->selectionModel()->selectedRows();
            b->setEnabled(action == MediumPortDisposition::connect_to_port
                ? rows.size() == 2 && ports_[rows[0].row()].host != ports_[rows[1].row()].host
                : !rows.empty());
        });
        b->setEnabled(false);
    };
    button(tr("Connect pair"), MediumPortDisposition::connect_to_port, "connectCircuitPorts");
    button(tr("Cap"), MediumPortDisposition::cap_here, "capCircuitPorts");
    button(tr("Open to domain"), MediumPortDisposition::open_to_domain, "openCircuitPorts");
    button(tr("External interface"), MediumPortDisposition::interface_to_external_model, "externalCircuitPorts");
    button(tr("Clear"), MediumPortDisposition::unresolved, "clearCircuitPorts");
}

void CircuitFillEditor::clearLink(int row) {
    auto& port = ports_[row];
    if (port.peer >= 0) {
        auto& former = ports_[port.peer];
        former.peer = -1;
        former.decision.disposition = MediumPortDisposition::unresolved;
        former.decision.peer_port_id.clear();
    }
    port.peer = -1;
    port.decision.peer_port_id.clear();
    port.decision.disposition = MediumPortDisposition::unresolved;
}

void CircuitFillEditor::assign(MediumPortDisposition disposition) {
    const auto selected = table_->selectionModel()->selectedRows();
    for (const auto& index : selected) clearLink(index.row());
    for (const auto& index : selected) {
        auto& port = ports_[index.row()];
        port.decision.disposition = disposition;
        if (disposition == MediumPortDisposition::connect_to_port) {
            port.peer = (index == selected.front() ? selected.back() : selected.front()).row();
            port.decision.peer_port_id = ports_[port.peer].decision.port_id;
        }
    }
    refreshBoundaries();
    edited_();
}

void CircuitFillEditor::refreshBoundaries() {
    for (int row = 0; row < table_->rowCount(); ++row) {
        const auto& port = ports_[row];
        QString text;
        switch (port.decision.disposition) {
        case MediumPortDisposition::connect_to_port: text = tr("To %1").arg(ports_[port.peer].label); break;
        case MediumPortDisposition::cap_here: text = tr("Capped"); break;
        case MediumPortDisposition::open_to_domain: text = tr("Open to domain"); break;
        case MediumPortDisposition::interface_to_external_model: text = tr("External interface"); break;
        case MediumPortDisposition::unresolved: text = tr("Undecided"); break;
        }
        table_->item(row, 3)->setText(text);
    }
}

MediumFillMode CircuitFillEditor::fillMode() const {
    return mode_->currentIndex() == 1 ? MediumFillMode::level : MediumFillMode::full;
}

QString CircuitFillEditor::configure(MediumGenerationRequest& request) const {
    request.id = name_->text().trimmed().toStdString();
    if (request.id.empty()) return tr("Enter a circuit ID for the inventory.");
    for (const auto& port : ports_) {
        if (port.decision.disposition == MediumPortDisposition::unresolved)
            return tr("Choose a boundary for %1.").arg(port.label);
        request.ports.push_back(port.decision);
    }
    request.fill_mode = fillMode();
    if (request.fill_mode == MediumFillMode::level) {
        request.target_volume_fraction = fraction_->value() / 100.0;
        request.complement_material_id = gas_->currentData().toString().toStdString();
    }
    return {};
}

} // namespace csgify
