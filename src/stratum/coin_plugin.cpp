// SPDX-License-Identifier: GPL-3.0-or-later
#include "pool_dialect.hpp"

namespace tst::stratum {

PoolPlugin pool_plugin(CoinId id) {
    const auto* entry = find_coin(id);
    if (!entry) throw std::invalid_argument("unknown coin");
    switch (id) {
    case CoinId::xwp:
        return {entry->algo, xwp_coin(), swap_pool_dialect()};
    }
    throw std::invalid_argument("coin has no pool plugin");
}

} // namespace tst::stratum
