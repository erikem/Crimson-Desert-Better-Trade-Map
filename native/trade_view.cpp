#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "map_quote.h"
#include "trade_cargo.h"
#include "trade_view.h"
#include "game_addresses.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <mutex>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace trade_map {
namespace {

const auto& store_table = game_address_ref(GameAddress::store_table);
const auto& item_table = game_address_ref(GameAddress::item_table);
const auto& npc_table = game_address_ref(GameAddress::npc_table);
const auto& character_table = game_address_ref(GameAddress::character_table);
const auto& knowledge_table = game_address_ref(GameAddress::knowledge_table);
const auto& stage_table = game_address_ref(GameAddress::stage_table);
const auto& map_type = game_address_ref(GameAddress::world_map_vtable);
const auto& widget_type = game_address_ref(GameAddress::widget_vtable);
const auto& icon_type = game_address_ref(GameAddress::map_icon_vtable);

struct Stock {
    std::uint16_t item;
    std::uint8_t side;
    const void* row;
    const void* item_row;
};

struct Store {
    std::uint16_t id;
    const void* row;
    std::uint16_t knowledge = UINT16_MAX;
    std::uint16_t stage = UINT16_MAX;
    std::array<float, 3> xyz{};
    std::vector<Stock> stock;
};

struct WidgetList {
    const void* const* entries;
    std::uint32_t count;
    std::uint32_t capacity;
};

struct PriceRequest {
    const Store* store;
    const Stock* stock;
};

std::mutex view_mutex;
std::shared_ptr<const TradeView> published;
Selection selected;
std::uint64_t selection_revision = 0;
std::atomic<bool> overlay_enabled{true};
std::shared_ptr<const std::vector<TradeGood>> catalog;
std::vector<Store> stores;
std::unordered_map<std::uint16_t, std::size_t> stages;
const void* last_map = nullptr;
const void* last_player = nullptr;
const void* last_levels = nullptr;
std::vector<std::uint32_t> last_knowledge;
std::shared_ptr<const Selection> discovered_offers;
std::uint64_t last_selection = 0;
bool reveal_posts = false;
bool last_reveal_posts = false;
std::uint64_t next_quotes = 0;
std::vector<PriceRequest> requests;
std::size_t cursor = 0;
TradePriceBook prices;
std::shared_ptr<const TradeRoutes> routes = std::make_shared<TradeRoutes>();
std::atomic<std::uint64_t> last_open_update{};
std::shared_ptr<const TradeCargo> cargo;
std::uint64_t next_cargo_read = 0;

template<class T>
T read(const void* object, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const std::byte*>(object) + offset, sizeof(value));
    return value;
}

const void* ptr(const void* object, std::size_t offset) {
    return object ? read<const void*>(object, offset) : nullptr;
}

const void* player_for(const std::byte* image) {
    return ptr(ptr(ptr(image, game_address(GameAddress::player_root)), 0x30), 0x50);
}

bool map_open(const void* map) {
    return read<std::uint8_t>(map, 0xb35) == 1 && read<float>(map, 0xaf8) > 0;
}

template<class Visitor>
bool visit_table(const std::byte* image, std::size_t rva, Visitor visit) {
    const auto table = ptr(image, rva);
    const auto entries = ptr(table, 0x18);
    if (!entries) {
        return false;
    }
    const auto count = read<std::uint32_t>(table, 0x20);
    if (count >= UINT16_MAX) {
        return false;
    }
    for (std::uint32_t ordinal = 0; ordinal < count; ++ordinal) {
        const auto row = ptr(entries, ordinal * 0x30u + 0x20u);
        if (!row || !visit(static_cast<std::uint16_t>(ordinal), row)) {
            return false;
        }
    }
    return true;
}

bool build_catalog(const std::byte* image) {
    std::unordered_map<std::uint16_t, const void*> items;
    std::unordered_map<std::uint16_t, std::size_t> store_index;
    std::vector<Store> pending;
    std::map<std::uint16_t, TradeGood> goods;
    if (!visit_table(image, item_table, [&](auto id, auto row) { items.emplace(id, row); return true; }) ||
        !visit_table(image, store_table, [&](auto id, auto row) {
            if (read<std::uint8_t>(row, 0x0e) != 1) {
                return true;
            }
            Store store{};
            store.id = id;
            store.row = row;
            const auto base = static_cast<const std::byte*>(ptr(row, 0x50));
            const auto count = read<std::uint32_t>(row, 0x58);
            if (!base && count) {
                return false;
            }
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto stock = base + i * 0x68u;
                const auto reference = ptr(stock, 0x38);
                if (!reference || ptr(stock, 0) != image + game_address(GameAddress::stock_vtable)) {
                    return false;
                }
                const auto item = read<std::uint16_t>(reference, 0x50);
                const auto found = items.find(item);
                if (found == items.end()) {
                    return false;
                }
                for (std::uint8_t side = 0; side != 2; ++side) {
                    if (!read<std::uint8_t>(stock, 0x35u + side)) {
                        continue;
                    }
                    auto& good = goods.try_emplace(item, TradeGood{
                        item, read<std::uint32_t>(found->second, 0), {false, false}
                    }).first->second;
                    good.sides[side] = true;
                    store.stock.push_back({item, side, stock, found->second});
                }
            }
            store_index.emplace(id, pending.size());
            pending.push_back(std::move(store));
            return true;
        })) {
        return false;
    }

    std::unordered_map<std::uint16_t, std::size_t> npc_to_store;
    std::unordered_map<std::uint16_t, std::size_t> character_to_store;
    std::unordered_map<std::uint16_t, std::size_t> stage_to_store;
    if (!visit_table(image, npc_table, [&](auto id, auto row) {
            const auto found = store_index.find(read<std::uint16_t>(row, 0x12));
            if (found != store_index.end()) {
                npc_to_store.emplace(id, found->second);
            }
            return true;
        }) ||
        !visit_table(image, character_table, [&](auto id, auto row) {
            const auto found = npc_to_store.find(read<std::uint16_t>(row, 0xa4));
            if (found != npc_to_store.end()) {
                character_to_store.emplace(id, found->second);
            }
            return true;
        }) ||
        !visit_table(image, knowledge_table, [&](auto id, auto row) {
            const auto characters = static_cast<const std::uint16_t*>(ptr(row, 0x38));
            const auto count = read<std::uint32_t>(row, 0x40);
            if (!characters && count) {
                return false;
            }
            for (std::uint32_t i = 0; i < count; ++i) {
                const auto found = character_to_store.find(characters[i]);
                if (found == character_to_store.end()) {
                    continue;
                }
                auto& store = pending[found->second];
                if (count != 1 || store.knowledge != UINT16_MAX) {
                    return false;
                }
                store.knowledge = id;
            }
            return true;
        }) ||
        !visit_table(image, stage_table, [&](auto id, auto row) {
            const auto metadata = ptr(row, 0x58);
            if (!metadata) {
                return true;
            }
            const auto found = character_to_store.find(read<std::uint16_t>(metadata, 0x78));
            if (found == character_to_store.end()) {
                return true;
            }
            auto& store = pending[found->second];
            if (read<std::uint8_t>(row, 0x50) != 5 || store.stage != UINT16_MAX) {
                return false;
            }
            store.stage = id;
            store.xyz = read<std::array<float, 3>>(row, 0x40);
            stage_to_store.emplace(id, found->second);
            return true;
        }) ||
        std::ranges::any_of(pending, [](const Store& entry) {
            return entry.stage == UINT16_MAX || entry.knowledge == UINT16_MAX;
        })) {
        return false;
    }
    auto entries = std::make_shared<std::vector<TradeGood>>();
    for (const auto& [item, good] : goods) {
        entries->push_back(good);
    }
    stores = std::move(pending);
    stages = std::move(stage_to_store);
    catalog = std::move(entries);
    return true;
}

bool collect_markers(const std::byte* image, const void* map, const std::vector<std::uint32_t>& knowledge,
                     std::vector<TradeMarker>& output) {
    const auto widget = ptr(map, 8);
    if (!widget) {
        return false;
    }
    const auto viewport = read<std::array<float, 4>>(widget, 0x70);
    const auto width = viewport[2] - viewport[0];
    const auto height = viewport[3] - viewport[1];
    const auto scale = read<float>(map, 0xaf8);
    if (!(width > 0 && height > 0 && scale > 0 && std::isfinite(scale))) {
        return false;
    }
    const auto center_x = read<float>(map, 0xab8);
    const auto center_z = read<float>(map, 0xabc);
    const auto project = [&](const Store& store) {
        return std::array{0.5f + (store.xyz[0] - center_x) / (1920.0f * scale),
                          0.5f - (store.xyz[2] - center_z) / (1080.0f * scale)};
    };
    const auto on_map = [](float x, float y) { return x >= 0 && x < 1 && y >= 0 && y < 1; };
    std::vector<const void*> pending{widget};
    std::unordered_set<const void*> visited;
    while (!pending.empty()) {
        const auto entry = pending.back();
        pending.pop_back();
        if (!entry || !visited.insert(entry).second || ptr(entry, 0) != image + widget_type) {
            return false;
        }
        const auto name = read<const char*>(entry, 0x108);
        if (name && std::string_view(name).starts_with("BtmNative")) {
            continue;
        }
        const auto children = read<WidgetList>(entry, 0x40);
        if (children.count > children.capacity || (!children.entries && children.count)) {
            return false;
        }
        for (std::uint32_t i = 0; i != children.count; ++i) {
            if (ptr(children.entries[i], 0x38) != entry) {
                return false;
            }
            pending.push_back(children.entries[i]);
        }
        const auto icon = ptr(entry, 0xe0);
        if (ptr(icon, 0) != image + icon_type || ptr(icon, 8) != entry || ptr(icon, 0x110) != map ||
            read<std::uint16_t>(icon, 0xde) != 416 || read<std::array<std::uint8_t, 3>>(icon, 0x1e0) !=
            std::array<std::uint8_t, 3>{}) {
            continue;
        }
        const auto key = read<std::uint32_t>(icon, 0xc8);
        if (key >= UINT16_MAX || key != read<std::uint32_t>(icon, 0xd8)) {
            continue;
        }
        const auto found = stages.find(static_cast<std::uint16_t>(key));
        if (found == stages.end() || !knowledge[found->second]) {
            continue;
        }
        const auto& store = stores[found->second];
        if (read<std::array<float, 3>>(icon, 0xe0) != store.xyz) {
            continue;
        }
        const auto amounts = prices.find(store.id);
        const auto box = read<std::array<float, 4>>(entry, 0xd0);
        // The controller's map transform and the icon's layout rectangle update separately.
        const auto [x, y] = project(store);
        if (box[0] < box[2] && box[1] < box[3] && on_map(x, y)) {
            const auto half_icon_width = (box[2] - box[0]) * 0.5f / width;
            output.push_back({store.id, x + half_icon_width, y,
                              amounts == prices.end() ? std::vector<TradePrice>{} : amounts->second});
        }
    }
    if (reveal_posts) {
        for (const auto& store : stores) {
            const auto amounts = prices.find(store.id);
            const auto [x, y] = project(store);
            if (on_map(x, y) &&
                std::ranges::find(output, store.id, &TradeMarker::store) == output.end()) {
                output.push_back({store.id, x, y,
                                  amounts == prices.end() ? std::vector<TradePrice>{} : amounts->second,
                                  knowledge[&store - stores.data()] != 0});
            }
        }
    }
    return true;
}

void publish(std::shared_ptr<const TradeView> snapshot) {
    std::scoped_lock lock(view_mutex);
    published = std::move(snapshot);
}

}  // namespace

bool active_map(const std::byte* image, const void* expected) {
    const auto manager = ptr(ptr(image, game_address(GameAddress::game_systems)), 0x10);
    const auto list = ptr(manager, 0xb8);
    if (!list) {
        return false;
    }
    const auto scenes = read<WidgetList>(list, 0);
    if (!scenes.entries || scenes.count > scenes.capacity) {
        return false;
    }
    for (std::uint32_t i = 0; i < scenes.count; ++i) {
        const auto scene = scenes.entries[i];
        if (ptr(scene, 0) != image + widget_type) {
            continue;
        }
        const auto widgets = read<WidgetList>(scene, 0x40);
        if (!widgets.entries || widgets.count > widgets.capacity) {
            continue;
        }
        for (std::uint32_t j = 0; j < widgets.count; ++j) {
            const auto widget = widgets.entries[j];
            const auto map = ptr(widget, 0xe0);
            if (ptr(map, 0) == image + map_type && ptr(map, 8) == widget) {
                return map == expected && map_open(map);
            }
        }
    }
    return false;
}

bool trade_map_visible() {
    const auto update = last_open_update.load(std::memory_order_relaxed);
    return update && GetTickCount64() - update < 160;
}

bool trade_overlay_enabled() {
    return overlay_enabled.load(std::memory_order_relaxed);
}

void toggle_trade_overlay() {
    overlay_enabled.store(!trade_overlay_enabled(), std::memory_order_relaxed);
}

std::shared_ptr<const TradeView> trade_view() {
    std::scoped_lock lock(view_mutex);
    return published;
}

Selection trade_selection() {
    std::scoped_lock lock(view_mutex);
    return selected;
}

std::optional<Selection> trade_selection_if_changed(std::uint64_t& revision) {
    std::scoped_lock lock(view_mutex);
    if (revision == selection_revision) {
        return std::nullopt;
    }
    revision = selection_revision;
    return selected;
}

void set_trade_filter(std::uint16_t item, std::uint8_t side, bool checked) {
    std::scoped_lock lock(view_mutex);
    auto& filters = selected.at(side);
    if (filters.test(item) != checked) {
        filters.set(item, checked);
        ++selection_revision;
    }
}

void toggle_trade_filter(std::uint16_t item, std::uint8_t side) {
    std::scoped_lock lock(view_mutex);
    selected.at(side).flip(item);
    ++selection_revision;
}

void clear_trade_filters() {
    std::scoped_lock lock(view_mutex);
    if (selected[0].any() || selected[1].any()) {
        selected = {};
        ++selection_revision;
    }
}

void select_trade_filters(std::span<const TradeGood> goods, std::optional<std::uint8_t> side) {
    Selection available;
    for (const auto& good : goods) {
        for (std::size_t index = 0; index < available.size(); ++index) {
            if (good.sides[index]) {
                available[index].set(good.item);
            }
        }
    }
    std::scoped_lock lock(view_mutex);
    if (side) {
        auto& current = selected.at(*side);
        current = current == available.at(*side) ? std::bitset<65536>{} : available.at(*side);
        ++selection_revision;
    } else if (selected != available) {
        selected = available;
        ++selection_revision;
    }
}

void select_trade_post(std::uint16_t store_id) {
    const auto store = std::ranges::find(stores, store_id, &Store::id);
    if (store == stores.end()) {
        OutputDebugStringA("TRADE_FILTER_POST_UNVERIFIED");
        return;
    }
    Selection offers;
    for (const auto& stock : store->stock) {
        offers[stock.side].set(stock.item);
    }
    std::scoped_lock lock(view_mutex);
    if (selected != offers) {
        selected = offers;
        ++selection_revision;
    }
}

void set_reveal_trade_posts(bool enabled) {
    reveal_posts = enabled;
}

void replace_trade_filters(std::span<const std::uint16_t> items, CargoFilter direction,
                           std::span<const TradeGood> goods) {
    Selection replacement;
    for (const auto item : items) {
        const auto good = std::ranges::lower_bound(goods, item, {}, &TradeGood::item);
        if (good == goods.end() || good->item != item) {
            continue;
        }
        if (direction != CargoFilter::buy && good->sides[0]) {
            replacement[0].set(item);
        }
        if (direction != CargoFilter::sell && good->sides[1]) {
            replacement[1].set(item);
        }
    }
    std::scoped_lock lock(view_mutex);
    if (selected != replacement) {
        selected = replacement;
        ++selection_revision;
    }
}

void rank_trade_prices(TradePriceBook& book, const Selection& selection) {
    std::unordered_map<std::uint32_t, std::vector<TradePrice*>> offers;
    for (auto& [store, quotes] : book) {
        for (auto& price : quotes) {
            price.medal = PriceMedal::none;
            if (price.amount > 0 && selection[price.side].test(price.item)) {
                offers[static_cast<std::uint32_t>(price.item) * 2 + price.side].push_back(&price);
            }
        }
    }
    for (auto& [key, item_offers] : offers) {
        const bool buy = (key & 1) != 0;
        std::ranges::sort(item_offers, [buy](const TradePrice* left, const TradePrice* right) {
            return buy ? left->amount < right->amount : left->amount > right->amount;
        });
        std::int64_t previous = 0;
        unsigned rank = 0;
        for (auto* price : item_offers) {
            if (price->amount != previous) {
                if (++rank > 3) {
                    break;
                }
                previous = price->amount;
            }
            price->medal = static_cast<PriceMedal>(rank);
        }
    }
}

TradeRoutes best_trade_routes(const TradePriceBook& book, const Selection& selection) {
    struct Offer {
        std::uint16_t store;
        const TradePrice* price;
    };
    using Offers = std::array<std::vector<Offer>, 2>;
    std::unordered_map<std::uint16_t, Offers> by_item;
    for (const auto& [store, quotes] : book) {
        for (const auto& quote : quotes) {
            if (selection[0].test(quote.item) && selection[1].test(quote.item)) {
                by_item[quote.item][quote.side].push_back({store, &quote});
            }
        }
    }
    TradeRoutes best;
    for (const auto& [item, offers] : by_item) {
        std::optional<TradeRoute> winner;
        for (const auto& buy : offers[1]) {
            if (!buy.price->units || *buy.price->units == 0) {
                continue;
            }
            const auto quantity = *buy.price->units;
            for (const auto& sell : offers[0]) {
                if (buy.store == sell.store) {
                    continue;
                }
                const auto regular = sell.price->over_limit_amount && sell.price->units
                    ? std::min(quantity, *sell.price->units) : quantity;
                const auto excess = quantity - regular;
                const auto low_price = sell.price->over_limit_amount.value_or(sell.price->amount);
                constexpr auto max = std::numeric_limits<std::int64_t>::max();
                if (buy.price->amount > max / quantity ||
                    (regular && sell.price->amount > max / regular) ||
                    (excess && low_price > max / excess)) {
                    OutputDebugStringW(L"Better Trade Map: TRADE_ROUTE_AMOUNT_OVERFLOW");
                    continue;
                }
                const auto full_value = sell.price->amount * regular;
                const auto discounted_value = low_price * excess;
                if (full_value > max - discounted_value) {
                    OutputDebugStringW(L"Better Trade Map: TRADE_ROUTE_AMOUNT_OVERFLOW");
                    continue;
                }
                const auto profit = full_value + discounted_value - buy.price->amount * quantity;
                if (!winner || profit > winner->profit ||
                    (profit == winner->profit &&
                     std::tie(buy.store, sell.store) < std::tie(winner->buy_store, winner->sell_store))) {
                    winner = TradeRoute{buy.store, sell.store, profit};
                }
            }
        }
        if (winner) {
            best.emplace(item, *winner);
        }
    }
    return best;
}

void update_trade_view(const std::byte* image, const void* map) {
    if (!map_open(map) || !active_map(image, map)) {
        if (last_map == map) {
            last_open_update.store(0, std::memory_order_relaxed);
            last_map = nullptr;
            publish(nullptr);
        }
        return;
    }
    const auto player = player_for(image);
    const auto component = ptr(ptr(player, 0x68), 0x150);
    const auto levels = ptr(component, 0x18);
    if (!levels || ptr(component, 0) != image + game_address(GameAddress::knowledge_vtable)) {
        last_open_update.store(0, std::memory_order_relaxed);
        last_map = nullptr;
        publish(nullptr);
        return;
    }
    last_open_update.store(GetTickCount64(), std::memory_order_relaxed);
    if (!catalog && !build_catalog(image)) {
        publish(std::make_shared<TradeView>(TradeView{nullptr, {}, "TRADE_CATALOG_UNVERIFIED", nullptr}));
        return;
    }
    const auto count = read<std::uint32_t>(component, 0x20);
    std::vector<std::uint32_t> knowledge;
    knowledge.reserve(stores.size());
    for (const auto& store : stores) {
        if (store.knowledge >= count) {
            publish(std::make_shared<TradeView>(TradeView{catalog, {}, "TRADE_KNOWLEDGE_UNVERIFIED", nullptr}));
            return;
        }
        knowledge.push_back(read<std::uint32_t>(levels, store.knowledge * 0x18u));
    }
    Selection selection;
    std::uint64_t revision;
    {
        std::scoped_lock lock(view_mutex);
        revision = selection_revision;
        if (last_selection != revision) {
            selection = selected;
        }
    }
    const auto now = GetTickCount64();
    if (player != last_player || map != last_map || now >= next_cargo_read) {
        auto current_cargo = std::make_shared<TradeCargo>(read_trade_cargo(image, player, *catalog));
        for (const auto error : {&TradeCargo::error, &TradeCargo::horse_error, &TradeCargo::camp_error, &TradeCargo::unpacked_error}) {
            const auto message = current_cargo.get()->*error;
            if (message && (!cargo || message != cargo.get()->*error)) {
                OutputDebugStringA(message);
            }
        }
        cargo = std::move(current_cargo);
        next_cargo_read = now + 500;
    }
    const bool changed = last_map != map || last_player != player || last_levels != levels ||
        knowledge != last_knowledge || reveal_posts != last_reveal_posts;
    if (changed) {
        auto offers = std::make_shared<Selection>();
        for (std::size_t i = 0; i < stores.size(); ++i) {
            if (knowledge[i] != 0) {
                for (const auto& stock : stores[i].stock) {
                    (*offers)[stock.side].set(stock.item);
                }
            }
        }
        discovered_offers = std::move(offers);
    }
    if (changed || last_selection != revision || (cursor == requests.size() && now >= next_quotes)) {
        if (last_selection == revision) {
            std::scoped_lock lock(view_mutex);
            revision = selection_revision;
            selection = selected;
        }
        if (changed || last_selection != revision) {
            prices.clear();
            routes = std::make_shared<TradeRoutes>();
        }
        requests.clear();
        for (std::size_t i = 0; i < stores.size(); ++i) {
            if (!reveal_posts && !knowledge[i]) {
                continue;
            }
            for (const auto& stock : stores[i].stock) {
                if (selection[stock.side].test(stock.item)) {
                    requests.push_back({&stores[i], &stock});
                }
            }
        }
        cursor = 0;
        last_selection = revision;
        last_map = map;
        last_player = player;
        last_levels = levels;
        last_knowledge = knowledge;
        last_reveal_posts = reveal_posts;
        next_quotes = now + 1000;
    }
    constexpr std::size_t rows_per_update = 8;
    const bool quoting = cursor < requests.size();
    const auto limit = std::min(cursor + rows_per_update, requests.size());
    for (; cursor < limit; ++cursor) {
        const auto& [store, stock] = requests[cursor];
        MapQuote answer{};
        const MapQuoteRequest request{player, stock->row, store->row, stock->item_row, store->xyz,
                                      static_cast<Side>(stock->side)};
        auto& list = prices[store->id];
        // Preserve stock order and replace individual rows during a periodic refresh.
        const auto existing = std::ranges::find_if(list, [&](const TradePrice& price) {
            return price.item == stock->item && price.side == stock->side;
        });
        if (query_map_quote(image, request, answer) && answer.currency == 2086 && answer.amount > 0) {
            const TradePrice price{stock->item, stock->side, answer.amount, PriceMedal::none, answer.units, answer.over_limit_amount};
            if (existing == list.end()) {
                list.push_back(price);
            } else {
                existing->amount = price.amount;
                existing->units = price.units;
                existing->over_limit_amount = price.over_limit_amount;
            }
        } else if (existing != list.end()) {
            list.erase(existing);
        }
    }
    if (quoting && cursor == requests.size()) {
        const auto filters = trade_selection();
        rank_trade_prices(prices, filters);
        routes = std::make_shared<TradeRoutes>(best_trade_routes(prices, filters));
        next_quotes = now + 1000;
    }
    auto view = std::make_shared<TradeView>();
    view->goods = catalog;
    view->cargo = cargo;
    view->discovered_offers = discovered_offers;
    view->routes = routes;
    if (!collect_markers(image, map, knowledge, view->markers)) {
        view->markers.clear();
        view->error = "TRADE_MARKERS_UNVERIFIED";
    }
    std::ranges::sort(view->markers, {}, &TradeMarker::store);
    publish(std::move(view));
}

}  // namespace trade_map
