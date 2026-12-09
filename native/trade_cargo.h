#pragma once

#include "trade_view.h"

namespace trade_map {

enum class CargoCarrier : char { horse = 'H', wagon = 'W' };

bool load_cargo_carriers(const wchar_t* path);
TradeCargo read_trade_cargo(const std::byte* image, const void* player, std::span<const TradeGood> goods);

}  // namespace trade_map
