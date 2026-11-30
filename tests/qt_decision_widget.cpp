#include "viewer_qt.hpp"

#include "csgify/session.hpp"

#include "material_inventory.hpp"
#include "recipe.hpp"
#include <BRepAlgoAPI_Cut.hxx>
#include <BRepPrimAPI_MakeCylinder.hxx>
#include <STEPControl_Writer.hxx>
#include "replay.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QPushButton>
#include <QSpinBox>
#include <QTableWidget>
#include <QTimer>
#include <QTreeWidget>
#include <QTemporaryDir>
#include <cassert>
#include <cmath>

namespace {

void exercise_bore_dialog(bool apply_fill, const std::function<bool()>& capture = {}) {
    auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
    assert(dialog);
    auto* density = dialog->findChild<QLineEdit*>("boreMassDensity");
    auto* preview = dialog->findChild<QPushButton*>("previewBoreFill");
    auto* apply = dialog->findChild<QPushButton*>("applyBoreFill");
    auto* number = dialog->findChild<QSpinBox*>();
    assert(density && preview && apply && number && !apply->isEnabled());
    auto* materials = dialog->findChild<QComboBox*>("boreFillMaterial");
    assert(materials && materials->currentData().toString() == "helium:8");
    const int solid = materials->findData(QStringLiteral("steel:9"));
    assert(solid >= 0);
    materials->setCurrentIndex(solid);
    preview->click();
    assert(apply->isEnabled() && density->isHidden());
    materials->setCurrentIndex(materials->count() - 1);
    assert(!apply->isEnabled() && !density->isHidden());
    assert(dialog->findChildren<QComboBox*>().size() == 1);
    density->setText("-1");
    preview->click();
    assert(!apply->isEnabled());
    number->setValue(1);  // already assigned to the wall
    density->setText("0.997");
    preview->click();
    assert(!apply->isEnabled());
    number->setValue(8);  // same transport number as helium:8
    preview->click();
    assert(!apply->isEnabled());
    number->setValue(7);
    preview->click();
    assert(apply->isEnabled());
    bool has_volume_and_caps = false;
    for (const auto* label : dialog->findChildren<QLabel*>()) {
        const QString text = label->text();
        if (text.contains("4523.89") && text.contains("mm³")
            && text.contains("(0, 0, 0) mm") && text.contains("(0, 0, 40) mm"))
            has_volume_and_caps = true;
    }
    assert(has_volume_and_caps);
    density->setText("0.998");
    assert(!apply->isEnabled());
    preview->click();
    if (capture) assert(capture());
    if (apply_fill) apply->click();
    else dialog->reject();
}

void exercise_circuit_dialog(bool commit) {
    auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
    assert(dialog);
    auto* table = dialog->findChild<QTableWidget*>("circuitPorts");
    auto* connect_ports = dialog->findChild<QPushButton*>("connectCircuitPorts");
    auto* cap = dialog->findChild<QPushButton*>("capCircuitPorts");
    auto* preview = dialog->findChild<QPushButton*>("previewBoreFill");
    auto* apply = dialog->findChild<QPushButton*>("applyBoreFill");
    assert(table && table->rowCount() == 4 && !apply->isEnabled());
    dialog->findChild<QLineEdit*>("circuitId")->setText("primary-cooling");
    auto* materials = dialog->findChild<QComboBox*>("boreFillMaterial");
    materials->setCurrentIndex(materials->count() - 1);
    dialog->findChild<QSpinBox*>()->setValue(7);
    dialog->findChild<QLineEdit*>("boreMassDensity")->setText("0.997");
    preview->click();
    assert(!apply->isEnabled());

    std::vector<int> joins, ends;
    for (int row = 0; row < 4; ++row) {
        const auto xyz = table->item(row, 1)->text().split(',');
        (xyz[2].toDouble() == 40 ? joins : ends).push_back(row);
    }
    assert(joins.size() == 2 && ends.size() == 2);
    auto select = [&](const std::vector<int>& rows) {
        table->clearSelection();
        for (const auto row : rows) table->selectionModel()->select(table->model()->index(row, 0),
            QItemSelectionModel::Select | QItemSelectionModel::Rows);
    };
    select(ends);
    connect_ports->click();
    select(joins);
    cap->click();
    preview->click();
    assert(!apply->isEnabled()); // Incorrectly paired distant ends.
    select(ends);
    cap->click();
    select(joins);
    connect_ports->click();
    preview->click();
    assert(apply->isEnabled());
    select({joins.front()});
    cap->click();
    assert(!apply->isEnabled() && table->item(joins.back(), 3)->text() == "Undecided");
    select(joins);
    connect_ports->click();
    assert(materials->findData(QStringLiteral("helium:8")) >= 0);
    dialog->findChild<QComboBox*>("circuitFillMode")->setCurrentIndex(1);
    assert(materials->findData(QStringLiteral("helium:8")) == -1);
    auto* gas = dialog->findChild<QComboBox*>("circuitGasMaterial");
    gas->setCurrentIndex(gas->findData(QStringLiteral("helium:8")));
    preview->click();
    assert(apply->isEnabled());
    if (commit) apply->click();
    else dialog->reject();
}

int exercise_circuit(const QString& directory) {
    const auto step = (directory + "/connected.step").toStdString();
    STEPControl_Writer writer;
    for (const double z : {0.0, 40.0}) {
        const gp_Ax2 axis(gp_Pnt(0, 0, z), gp_Dir(0, 0, 1));
        BRepAlgoAPI_Cut cut(BRepPrimAPI_MakeCylinder(axis, 10, 40).Shape(),
                            BRepPrimAPI_MakeCylinder(axis, 6, 40).Shape());
        assert(cut.IsDone());
        assert(writer.Transfer(cut.Shape(), STEPControl_AsIs) == IFSelect_RetDone);
    }
    assert(writer.Write(step.c_str()) == IFSelect_RetDone);
    auto session = csgify::create_session({});
    const auto log = (directory + "/circuit.log").toStdString();
    csgify::attach_decision_log(*session, log, step);
    const auto doc = csgify::load_step(*session, step);
    csgify::MaterialDefinition gas;
    gas.id = "helium:8";
    gas.phase = csgify::MaterialPhase::gas;
    gas.density = -0.000166;
    assert(csgify::define_material(*session, doc, gas).ok);
    auto report = csgify::analyze(*session, doc, csgify::ReportIdMode::scoped).report;
    assert(report.solids.size() == 2 &&
           report.solids[0].component_instance_id != report.solids[1].component_instance_id);
    const auto revision = csgify::document_revision(*session, doc);
    return csgify::run_qt_decision_widget_smoke(*session, step, doc, [&](QMainWindow& window, const auto&) {
        auto* tree = window.findChild<QTreeWidget*>("modelStatusTree");
        auto* fill = window.findChild<QPushButton*>("fillBoreButton");
        auto* root = tree->topLevelItem(0);
        tree->setCurrentItem(root->child(0));
        root->child(1)->setSelected(true);
        assert(fill->text() == "Fill circuit…" && fill->isEnabled());
        QTimer::singleShot(0, [] { exercise_circuit_dialog(false); });
        fill->click();
        assert(csgify::document_revision(*session, doc) == revision);
        QTimer::singleShot(0, [] { exercise_circuit_dialog(true); });
        fill->click();
        assert(csgify::document_revision(*session, doc) == revision + 1);
        const auto& applied = csgify::last_report(*session);
        assert(applied.derived_regions.size() == 1 && applied.derived_regions[0].host_components.size() == 2);
        assert(applied.derived_regions[0].certificate.network_connection_count == 1);
        const auto groups = tree->findItems("primary-cooling", Qt::MatchExactly | Qt::MatchRecursive, 0);
        assert(groups.size() == 1 && groups[0]->childCount() == 2);
        assert(!fill->isEnabled());
        const auto inventory = csgify::measure_material_inventory(*session, doc);
        for (int material : {7, 8})
            assert(std::abs(inventory.at({material, "primary-cooling"}).modeled_cm3
                            - std::acos(-1.0)*36*40/1000) < 1e-6);
        const auto recipe = (directory + "/circuit.lua").toStdString();
        assert(csgify::compact_log_to_recipe(log, recipe) == 0);
        auto replay = csgify::reconstruct_recipe_session((directory + "/circuit.json").toStdString(),
            step, {}, {}, {}, false);
        assert(replay.status == 0 && replay.session);
        assert(csgify::last_report(*replay.session).derived_regions.size() == 1);
        window.findChild<QPushButton*>("undoGeometryButton")->click();
        assert(csgify::last_report(*session).derived_regions.empty());
        assert(tree->findItems("primary-cooling", Qt::MatchExactly | Qt::MatchRecursive, 0).empty());
        return 0;
    });
}

} // namespace

int main(int argc, char** argv) {
    assert(argc == 2 || argc == 3);
    const bool bore = argc == 3 && std::string(argv[2]) == "--fill-bore";
    QTemporaryDir output;
    if (argc == 2 && std::string(argv[1]) == "--fill-circuit") return exercise_circuit(output.path());
    csgify::SessionPtr session = csgify::create_session({});
    if (bore) csgify::attach_decision_log(*session,
        output.filePath("fill.log").toStdString(), argv[1]);
    const csgify::DocumentId document = csgify::load_step(*session, argv[1]);
    if (bore) {
        csgify::MaterialDefinition gas;
        gas.id = "helium:8";
        gas.phase = csgify::MaterialPhase::gas;
        gas.density = -0.000166;
        assert(csgify::define_material(*session, document, gas).ok);
        csgify::MaterialDefinition steel;
        steel.id = "steel:9";
        steel.phase = csgify::MaterialPhase::solid;
        steel.density = -7.85;
        assert(csgify::define_material(*session, document, steel).ok);
    }
    const csgify::CommandResult analysis = csgify::analyze(
        *session, document, csgify::ReportIdMode::scoped);
    assert(analysis.ok);
    if (argc == 3 && std::string(argv[2]) == "--heal-bore") {
        return csgify::run_qt_decision_widget_smoke(*session, argv[1], document,
            [&](QMainWindow& window, const auto&) {
                auto* tree = window.findChild<QTreeWidget*>("modelStatusTree");
                auto* heal = window.findChild<QPushButton*>("healBoreButton");
                assert(tree && heal);
                tree->setCurrentItem(tree->topLevelItem(0)->child(0));
                const auto revision = csgify::document_revision(*session, document);
                for (bool commit : {false, true}) {
                    QTimer::singleShot(0, [commit] {
                        auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                        assert(dialog);
                        dialog->findChild<QComboBox*>("healingHardware")->setCurrentIndex(1);
                        dialog->findChild<QLineEdit*>("healingDocumentBudget")->setText("6%");
                        dialog->findChild<QLineEdit*>("healingBodyBudget")->setText("100%");
                        auto* apply = dialog->findChild<QPushButton*>("applyHealing");
                        assert(!apply->isEnabled());
                        dialog->findChild<QPushButton*>("previewHealing")->click();
                        assert(apply->isEnabled());
                        if (commit) apply->click();
                        else dialog->reject();
                    });
                    heal->click();
                    assert(csgify::document_revision(*session, document) == revision + (commit ? 1 : 0));
                }
                assert(csgify::last_report(*session).solids.size() == 1);
                assert(csgify::last_report(*session).solids[0].face_count == 6);
                window.findChild<QPushButton*>("undoGeometryButton")->click();
                assert(csgify::last_report(*session).solids.size() == 2);
                return 0;
            });
    }
    if (bore) {
        return csgify::run_qt_decision_widget_smoke(*session, argv[1], document, [&](QMainWindow& window, const std::function<bool()>& capture) {
            auto* tree = window.findChild<QTreeWidget*>("modelStatusTree");
            auto* fill = window.findChild<QPushButton*>("fillBoreButton");
            auto* undo = window.findChild<QPushButton*>("undoGeometryButton");
            assert(tree && fill && undo && !fill->isEnabled());
            tree->setCurrentItem(tree->topLevelItem(0)->child(0));
            const QString host_id = tree->currentItem()->data(0, Qt::UserRole).toString();
            const auto revision = csgify::document_revision(*session, document);
            assert(fill->isEnabled());
            QTimer::singleShot(0, [] { exercise_bore_dialog(false); });
            fill->click();
            assert(csgify::document_revision(*session, document) == revision);
            assert(csgify::last_report(*session).materials.size() == analysis.report.materials.size());
            QTimer::singleShot(0, [&] { exercise_bore_dialog(true, capture); });
            fill->click();
            const auto& applied = csgify::last_report(*session);
            assert(applied.derived_regions.size() == 1 && !fill->isEnabled());
            assert(std::abs(applied.materials.back().density + 0.998) < 1e-10);
            assert(applied.materials.back().phase == csgify::MaterialPhase::unknown);
            assert(tree->currentItem()->data(0, Qt::UserRole).toString() == host_id);
            assert(tree->currentItem()->isExpanded() && tree->currentItem()->childCount() == 1);
            assert(tree->currentItem()->child(0)->text(0).contains("material:7"));
            assert(csgify::compact_log_to_recipe(output.filePath("fill.log").toStdString(),
                output.filePath("fill.lua").toStdString()) == 0);
            auto restored = csgify::reconstruct_recipe_session(output.filePath("fill.json").toStdString(),
                argv[1], {}, {}, {}, false);
            assert(restored.status == 0 && restored.session);
            assert(csgify::last_report(*restored.session).derived_regions.size() == 1);
            assert(csgify::last_report(*restored.session).materials.back().phase == csgify::MaterialPhase::unknown);
            auto* inventory = window.findChild<QPushButton*>("materialInventoryButton");
            assert(inventory && inventory->isEnabled());
            auto check_inventory = [&](int count) {
                QTimer::singleShot(0, [count] {
                    auto* dialog = qobject_cast<QDialog*>(QApplication::activeModalWidget());
                    assert(dialog);
                    const auto* table = dialog->findChild<QTableWidget*>("materialInventoryTable");
                    assert(table && table->rowCount() == count);
                    if (count == 3) {
                        assert(table->item(2, 1)->text().startsWith("medium:bore:"));
                        assert(table->item(2, 5)->text() == "Generated medium (1)");
                    }
                    dialog->accept();
                });
                inventory->click();
            };
            check_inventory(3);
            assert(!undo->isHidden());
            undo->click();
            assert(fill->isEnabled() && tree->currentItem()->childCount() == 0);
            assert(csgify::last_report(*session).materials.size() == analysis.report.materials.size());
            assert(csgify::last_report(*session).derived_regions.empty());
            check_inventory(1);
            return 0;
        });
    }
    assert(analysis.report.solids_requiring_decomposition > 0);
    return csgify::run_qt_decision_widget_smoke(
        *session, argv[1], document);
}
