#include "material_inventory_dialog.hpp"

#include <QDialog>
#include <QDialogButtonBox>
#include <QFileDialog>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QTableWidget>
#include <QVBoxLayout>

#include <sstream>

namespace csgify {

void show_material_inventory(QWidget* parent, const Session& session, const DocumentId& document,
                             ExpectedVolumes& expected, QString& reference_file) {
    MaterialInventory measured;
    try {
        measured = measure_material_inventory(session, document);
    } catch (const std::exception& error) {
        QMessageBox::warning(parent, QObject::tr("Material inventory"), QString::fromUtf8(error.what()));
        return;
    }
    QDialog dialog(parent);
    dialog.setWindowTitle(QObject::tr("Material inventory · revision %1")
                              .arg(document_revision(session, document)));
    dialog.resize(1000, 420);
    auto* layout = new QVBoxLayout(&dialog);
    auto* reference = new QLabel(&dialog);
    reference->setTextFormat(Qt::PlainText);
    reference->setWordWrap(true);
    layout->addWidget(reference);
    auto* table = new QTableWidget(&dialog);
    table->setObjectName("materialInventoryTable");
    table->setColumnCount(7);
    table->setHorizontalHeaderLabels({QObject::tr("Material"), QObject::tr("Circuit"),
        QObject::tr("Modeled (cm³)"), QObject::tr("Expected (cm³)"), QObject::tr("Difference (cm³)"),
        QObject::tr("Assignment source"), QObject::tr("Zero-density bodies")});
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(table);

    MaterialInventory compared;
    auto refresh = [&]() {
        compared = compare_material_inventory(measured, expected);
        reference->setText(reference_file.isEmpty() ? QObject::tr("Load expected volumes to compare against this model.")
                                                     : QObject::tr("Expected volumes from %1").arg(reference_file));
        table->setRowCount(static_cast<int>(compared.size()));
        int r = 0;
        for (const auto& [key, row] : compared) {
            auto set = [&](int column, const QString& text) {
                table->setItem(r, column, new QTableWidgetItem(text));
            };
            set(0, QString::number(key.first));
            set(1, key.second.empty() ? QObject::tr("Material total") : QString::fromStdString(key.second));
            set(2, QString::number(row.modeled_cm3, 'g', 10));
            set(3, row.expected_cm3 ? QString::number(*row.expected_cm3, 'g', 10) : QStringLiteral("—"));
            set(4, row.expected_cm3 ? QString::number(row.modeled_cm3 - *row.expected_cm3, 'g', 10) : QStringLiteral("—"));
            set(5, QString::fromStdString(inventory_assignment_summary(row)));
            set(6, QString::number(row.zero_density_bodies));
            ++r;
        }
    };
    refresh();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    auto* load = buttons->addButton(QObject::tr("Load expected volumes…"), QDialogButtonBox::ActionRole);
    auto* save = buttons->addButton(QObject::tr("Export CSV…"), QDialogButtonBox::ActionRole);
    layout->addWidget(buttons);
    QObject::connect(load, &QPushButton::clicked, &dialog, [&]() {
        const auto path = QFileDialog::getOpenFileName(&dialog, QObject::tr("Expected volumes"),
                                                       reference_file, QObject::tr("JSON files (*.json);;All files (*)"));
        if (path.isEmpty()) return;
        try {
            expected = read_expected_volumes(path.toStdString());
            reference_file = path;
            refresh();
        } catch (const std::exception& error) {
            QMessageBox::warning(&dialog, QObject::tr("Expected volumes"), QString::fromUtf8(error.what()));
        }
    });
    QObject::connect(save, &QPushButton::clicked, &dialog, [&]() {
        const auto path = QFileDialog::getSaveFileName(&dialog, QObject::tr("Export material inventory"),
                                                       "material-inventory.csv", QObject::tr("CSV files (*.csv)"));
        if (path.isEmpty()) return;
        std::ostringstream contents;
        write_material_inventory_csv(contents, compared);
        const auto data = QByteArray::fromStdString(contents.str());
        QSaveFile file(path);
        if (!file.open(QIODevice::WriteOnly) || file.write(data) != data.size() || !file.commit())
            QMessageBox::warning(&dialog, QObject::tr("Inventory export failed"), file.errorString());
    });
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    dialog.exec();
}

} // namespace csgify
