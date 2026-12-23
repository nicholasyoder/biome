// SPDX-License-Identifier: LGPL-3.0-or-later
//
// Build-time tool: writes key_actions_json() to argv[1].

#include "core/keybinding_table.h"

#include <QSaveFile>

int main(int argc, char **argv) {
    if (argc != 2) {
        return 2;
    }
    QSaveFile file(QString::fromLocal8Bit(argv[1]));
    return file.open(QIODevice::WriteOnly) && file.write(key_actions_json()) > 0 && file.commit() ? 0 : 1;
}
