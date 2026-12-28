#include "DropBoard.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <ranges>

namespace DropBoard {

std::optional<QList<int>> emptyBays(float loaded, int bays)
{
    const int mask = static_cast<int>(std::lround(loaded));
    if (mask < 1 || mask >= (1 << bays)) {
        return std::nullopt;
    }
    QList<int> empty;
    std::ranges::copy_if(std::views::iota(1, bays + 1), std::back_inserter(empty),
                         [mask, bays](int bay) { return (mask & (1 << (bays - bay))) == 0; });
    return empty;
}

}  // namespace DropBoard
