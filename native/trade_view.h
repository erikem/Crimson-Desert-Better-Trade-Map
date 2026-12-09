#pragma once

#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace trade_map {

struct TradeGood {
    std::uint16_t item;
    std::uint32_t id;
    std::array<bool, 2> sides;
};

enum class PriceMedal : std::uint8_t { none, gold, silver, bronze };

struct TradePrice {
    std::uint16_t item;
    std::uint8_t side;
    std::int64_t amount;
    PriceMedal medal = PriceMedal::none;
    std::optional<std::uint32_t> units = std::nullopt;
    std::optional<std::int64_t> over_limit_amount = std::nullopt;
};

using TradePriceBook = std::unordered_map<std::uint16_t, std::vector<TradePrice>>;

struct TradeRoute {
    std::uint16_t buy_store;
    std::uint16_t sell_store;
    std::int64_t profit;
};

using TradeRoutes = std::unordered_map<std::uint16_t, TradeRoute>;

struct TradeMarker {
    std::uint16_t store;
    float right;
    float middle;
    std::vector<TradePrice> prices;
    bool discovered = true;
};

struct CargoItem {
    std::uint16_t item;
    std::int64_t quantity;
};

struct CargoLoad {
    std::uint32_t roster_id;
    bool summoned;
    std::string name;
    std::vector<CargoItem> items;
};

struct TradeCargo {
    std::vector<CargoItem> horse;
    std::vector<CargoLoad> wagons;
    std::vector<CargoItem> camp;
    std::vector<CargoItem> unpacked;
    const char* error = nullptr;
    const char* horse_error = nullptr;
    const char* camp_error = nullptr;
    const char* unpacked_error = nullptr;
};

using Selection = std::array<std::bitset<65536>, 2>;

struct TradeView {
    std::shared_ptr<const std::vector<TradeGood>> goods;
    std::vector<TradeMarker> markers;
    const char* error = nullptr;
    std::shared_ptr<const TradeCargo> cargo;
    std::shared_ptr<const Selection> discovered_offers = nullptr;
    std::shared_ptr<const TradeRoutes> routes = nullptr;
};


void update_trade_view(const std::byte* image, const void* map);
std::shared_ptr<const TradeView> trade_view();
Selection trade_selection();
std::optional<Selection> trade_selection_if_changed(std::uint64_t& revision);
void set_trade_filter(std::uint16_t item, std::uint8_t side, bool checked);
void toggle_trade_filter(std::uint16_t item, std::uint8_t side);
void clear_trade_filters();
void select_trade_filters(std::span<const TradeGood> goods, std::optional<std::uint8_t> side);
void set_reveal_trade_posts(bool enabled);
void select_trade_post(std::uint16_t store);
enum class CargoFilter { buy, sell, both };
void replace_trade_filters(std::span<const std::uint16_t> items, CargoFilter direction,
                           std::span<const TradeGood> goods);
TradeRoutes best_trade_routes(const TradePriceBook& book, const Selection& selection);
void rank_trade_prices(TradePriceBook& book, const Selection& selection);
bool trade_names_ready();
bool trade_map_visible();
bool trade_overlay_enabled();
void toggle_trade_overlay();
bool install_trade_renderer();
void report_trade_ui(const wchar_t* line);

}  // namespace trade_map
