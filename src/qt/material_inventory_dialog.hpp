#pragma once

#include "../material_inventory.hpp"

#include <QString>

class QWidget;

namespace csgify {
void show_material_inventory(QWidget* parent, const Session& session, const DocumentId& document,
                             ExpectedVolumes& expected, QString& reference_file);
}
