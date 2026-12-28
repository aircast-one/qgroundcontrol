#pragma once

#include <QtCore/QList>
#include <optional>

namespace DropBoard {

std::optional<QList<int>> emptyBays(float loaded, int bays);

}  // namespace DropBoard
