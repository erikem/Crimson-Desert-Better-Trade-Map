#include "trade_cargo.h"
#include "trade_locale.h"
#include "game_addresses.h"

#include <algorithm>
#include <charconv>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <limits>
#include <unordered_map>

namespace trade_map {
namespace {

struct Carrier {
    CargoCarrier kind;
    std::string name;
};

std::unordered_map<std::uint32_t, Carrier> carriers;

struct Array {
    const std::byte* entries;
    std::uint32_t count;
    std::uint32_t capacity;

    bool valid() const { return count <= capacity && (entries || count == 0); }
};

template <typename T>
T read(const void* object, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const std::byte*>(object) + offset, sizeof(value));
    return value;
}

const void* pointer(const void* object, std::size_t offset) {
    return object ? read<const void*>(object, offset) : nullptr;
}

std::vector<CargoItem> cargo_items(const Array& slots, std::span<const TradeGood> goods) {
    std::map<std::uint16_t, std::int64_t> quantities;
    for (std::uint32_t index = 0; index < slots.count; ++index) {
        const auto slot = slots.entries + index * 0xc8;
        const auto quantity = read<std::int64_t>(slot, 0x10);
        if (quantity <= 0) {
            continue;
        }
        const auto item = read<std::uint16_t>(slot, 8);
        const auto good = std::ranges::lower_bound(goods, item, {}, &TradeGood::item);
        if (good != goods.end() && good->item == item) {
            quantities[item] += quantity;
        }
    }
    std::vector<CargoItem> result;
    result.reserve(quantities.size());
    for (const auto& [item, quantity] : quantities) {
        result.push_back({item, quantity});
    }
    return result;
}

TradeCargo failure(const char* error) {
    TradeCargo result;
    result.error = error;
    return result;
}

}  // namespace

bool load_cargo_carriers(const wchar_t* path) {
    std::ifstream input{std::filesystem::path(path)};
    std::unordered_map<std::uint32_t, Carrier> catalog;
    std::string line;
    bool horse = false;
    bool wagon = false;
    while (std::getline(input, line)) {
        if (line.size() < 3 || line[1] != '\t' || (line[0] != 'H' && line[0] != 'W')) {
            return false;
        }
        std::uint32_t id = 0;
        const auto separator = line.find('\t', 2);
        if (separator == std::string::npos || separator + 1 == line.size()) {
            return false;
        }
        const auto end = line.data() + separator;
        const auto parsed = std::from_chars(line.data() + 2, end, id);
        if (parsed.ec != std::errc{} || parsed.ptr != end ||
            !catalog.emplace(id, Carrier{static_cast<CargoCarrier>(line[0]), line.substr(separator + 1)}).second) {
            return false;
        }
        horse |= line[0] == 'H';
        wagon |= line[0] == 'W';
    }
    if (!input.eof() || !horse || !wagon) {
        return false;
    }
    carriers = std::move(catalog);
    return true;
}

TradeCargo read_trade_cargo(const std::byte* image, const void* player, std::span<const TradeGood> goods) {
    if (carriers.empty()) {
        return failure("TRADE_CARGO_CARRIERS_UNAVAILABLE");
    }
    const auto components = pointer(player, 0x68);
    const auto inventory = pointer(components, 0xb8);
    const auto clan = pointer(components, 0x110);
    const auto characters = pointer(image, game_address(GameAddress::character_table));
    if (pointer(inventory, 0) != image + game_address(GameAddress::inventory_vtable) || pointer(clan, 0) != image + game_address(GameAddress::clan_vtable) ||
        pointer(inventory, 8) != player || pointer(clan, 8) != player || !characters) {
        return failure("TRADE_CARGO_COMPONENTS_UNVERIFIED");
    }
    const auto buckets = read<Array>(inventory, 0x18);
    const auto roster = read<Array>(clan, 0x18);
    const auto entries = pointer(characters, 0x18);
    const auto count = read<std::uint32_t>(characters, 0x20);
    if (!buckets.valid() || !roster.valid() || !entries) {
        return failure("TRADE_CARGO_TABLES_UNVERIFIED");
    }

    TradeCargo result;
    constexpr std::array<std::uint16_t, 3> inventory_types{1, 7, 8};
    std::array<const void*, inventory_types.size()> sources{};
    for (std::uint32_t index = 0; index < buckets.count; ++index) {
        const auto bucket = pointer(buckets.entries, index * sizeof(void*));
        if (!bucket) {
            return failure("TRADE_CARGO_BUCKET_UNVERIFIED");
        }
        const auto type = std::ranges::find(inventory_types, read<std::uint16_t>(bucket, 0x10));
        if (type != inventory_types.end()) {
            auto& source = sources[type - inventory_types.begin()];
            if (source) {
                return failure("TRADE_CARGO_BUCKET_AMBIGUOUS");
            }
            source = bucket;
        }
    }
    const auto [character_inventory, personal_storage, trade_warehouse] = sources;
    if (trade_warehouse && read<Array>(trade_warehouse, 0).valid()) {
        result.camp = cargo_items(read<Array>(trade_warehouse, 0), goods);
    } else {
        result.camp_error = "TRADE_CAMP_BUCKET_UNVERIFIED";
    }

    const auto item_table = pointer(image, game_address(GameAddress::item_table));
    const auto item_entries = pointer(item_table, 0x18);
    std::map<std::uint16_t, std::int64_t> unpacked;
    for (const auto source : {character_inventory, personal_storage}) {
        if (!item_entries || !source || !read<Array>(source, 0).valid()) {
            result.unpacked_error = "TRADE_UNPACKED_BUCKET_UNVERIFIED";
            break;
        }
        const auto slots = read<Array>(source, 0);
        for (std::uint32_t index = 0; index < slots.count; ++index) {
            const auto slot = slots.entries + index * 0xc8;
            const auto quantity = read<std::int64_t>(slot, 0x10);
            if (quantity <= 0) {
                continue;
            }
            const auto ordinal = read<std::uint16_t>(slot, 8);
            const auto row = ordinal < read<std::uint32_t>(item_table, 0x20) ?
                pointer(item_entries, ordinal * 0x30u + 0x20u) : nullptr;
            if (!row) {
                result.unpacked_error = "TRADE_UNPACKED_ITEM_UNVERIFIED";
                break;
            }
            const auto packed_id = trade_packed_id(read<std::uint32_t>(row, 0));
            if (!packed_id) {
                continue;
            }
            const auto good = std::ranges::find(goods, *packed_id, &TradeGood::id);
            if (good == goods.end()) {
                result.unpacked_error = "TRADE_UNPACKED_PACKED_ITEM_MISSING";
                break;
            }
            auto& total = unpacked[good->item];
            if (quantity > std::numeric_limits<std::int64_t>::max() - total) {
                result.unpacked_error = "TRADE_UNPACKED_QUANTITY_OUT_OF_RANGE";
                break;
            }
            total += quantity;
        }
        if (result.unpacked_error) {
            break;
        }
    }
    if (!result.unpacked_error) {
        for (const auto& [item, quantity] : unpacked) {
            result.unpacked.push_back({item, quantity});
        }
    }
    for (std::uint32_t index = 0; index < roster.count; ++index) {
        const auto entry = pointer(roster.entries, index * sizeof(void*));
        if (!entry) {
            return failure("TRADE_CARGO_ROSTER_ENTRY_UNVERIFIED");
        }
        const auto ordinal = read<std::uint16_t>(entry, 0x24);
        if (ordinal >= count) {
            return failure("TRADE_CARGO_CHARACTER_UNVERIFIED");
        }
        const auto character = pointer(entries, ordinal * 0x30u + 0x20u);
        if (!character) {
            return failure("TRADE_CARGO_CHARACTER_UNVERIFIED");
        }
        const auto type = carriers.find(read<std::uint32_t>(character, 0));
        if (type == carriers.end()) {
            continue;
        }
        const auto slots = read<Array>(entry, 0x170);
        if (!slots.valid()) {
            return failure("TRADE_CARGO_SLOTS_UNVERIFIED");
        }
        auto items = cargo_items(slots, goods);
        if (type->second.kind == CargoCarrier::wagon) {
            result.wagons.push_back({read<std::uint32_t>(entry, 0x28),
                                     read<std::uint32_t>(entry, 0x50) != 0, type->second.name, std::move(items)});
        } else if (!items.empty()) {
            if (!result.horse.empty()) {
                result.horse_error = "TRADE_CARGO_HORSE_AMBIGUOUS";
            } else {
                result.horse = std::move(items);
            }
        }
    }
    std::ranges::sort(result.wagons, {}, &CargoLoad::roster_id);
    return result;
}

}  // namespace trade_map
