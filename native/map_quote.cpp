#include "map_quote.h"
#include "game_addresses.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <intrin.h>

namespace trade_map {
namespace {

constexpr std::uint16_t invalid_ordinal = 0xffff;
constexpr auto unlimited_units = std::numeric_limits<std::uint32_t>::max();
const auto& client_world_root = game_address_ref(GameAddress::client_world);
const auto& region_table_root = game_address_ref(GameAddress::region_table);
const auto& post_quote_enabled = game_address_ref(GameAddress::post_quote_enabled);
const auto& post_quote_rate = game_address_ref(GameAddress::post_quote_rate);

struct alignas(16) ItemDescriptor {
    std::array<std::byte, 0xd0> storage;
};

struct RegionBuffer {
    std::uint16_t* entries;
    std::uint32_t count;
    std::uint32_t capacity;
};

struct RegionOutput {
    RegionBuffer* buffer;
    std::uint64_t reserved;
};

template <typename T>
T field(const void* object, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const std::byte*>(object) + offset, sizeof(value));
    return value;
}

template <typename Function>
Function callable(const std::byte* image, std::size_t rva) {
    return reinterpret_cast<Function>(image + rva);
}

const void* live_store(const void* market, std::uint16_t store_key) {
    const auto bucket_count = field<std::uint32_t>(market, 0x28);
    const auto store_count = field<std::uint32_t>(market, 0x2c);
    if (bucket_count == 0 || store_count == 0) {
        return nullptr;
    }
    const auto bucket = field<const std::byte*>(market, 0x38) + (store_key % bucket_count) * 0x100;
    const auto size = field<std::uint32_t>(bucket, 0);
    if (size > 31) {
        return nullptr;
    }
    const auto entries = field<const void* const*>(market, 0x40);
    for (std::uint32_t pair = 0; pair < size; ++pair) {
        if (field<std::uint32_t>(bucket, 8 + pair * 8) != store_key) {
            continue;
        }
        const auto index = field<std::uint32_t>(bucket, 12 + pair * 8);
        if (index >= store_count || field<std::uint16_t>(entries[index], 4) != store_key) {
            return nullptr;
        }
        return static_cast<const std::byte*>(entries[index]) + 8;
    }
    return nullptr;
}

std::uint16_t territory_at(const std::byte* image, const std::array<float, 3>& point) {
    const auto world = field<const void*>(image, client_world_root);
    if (!world) {
        return invalid_ordinal;
    }
    const auto world_owner = field<const void*>(world, 0x78);
    const auto field_object = world_owner ? field<const void*>(world_owner, 0) : nullptr;
    if (!field_object) {
        return invalid_ordinal;
    }
    const auto vtable = field<const std::byte*>(field_object, 0);
    using RegionQuery = void (*)(const void*, const float*, RegionOutput*);
    const auto query = field<RegionQuery>(vtable, 0xb8);
    if (query != callable<RegionQuery>(image, game_address(GameAddress::query_region))) {
        return invalid_ordinal;
    }

    alignas(16) const std::array<float, 4> position{point[0], point[1], point[2], 0.0f};
    std::array<std::uint16_t, 100> inline_regions;
    RegionBuffer buffer{inline_regions.data(), 0, static_cast<std::uint32_t>(inline_regions.size())};
    RegionOutput output{&buffer, 0};
    query(field_object, position.data(), &output);

    std::uint16_t territory = invalid_ordinal;
    const auto region_table = field<const void*>(image, region_table_root);
    using FindRegion = const void* (*)(const void*, std::uint16_t);
    if (buffer.entries && buffer.count <= buffer.capacity) {
        for (std::uint32_t i = 0; i < buffer.count; ++i) {
            const auto region = callable<FindRegion>(image, game_address(GameAddress::find_region))(region_table, buffer.entries[i]);
            if (region && field<std::uint8_t>(region, 0x0d) == 5) {
                territory = buffer.entries[i];
                break;
            }
        }
    }

    if (buffer.entries && buffer.entries != inline_regions.data()) {
        callable<void (*)()>(image, game_address(GameAddress::initialize_allocator))();
        const auto tls_array = reinterpret_cast<const void* const*>(__readgsqword(0x58));
        const auto allocator = field<std::uint8_t>(tls_array[0], 0x20e) ? game_address(GameAddress::free_region_thread) : game_address(GameAddress::free_region_global);
        callable<void (*)(void*)>(image, allocator)(buffer.entries);
    }
    return territory;
}

}  // namespace

bool query_map_quote(const std::byte* image, const MapQuoteRequest& request, MapQuote& quote) {
    if (!image || !request.player || !request.stock || !request.store_row || !request.item_row) {
        return false;
    }
    const bool buy = request.side == Side::buy;
    if (!buy && request.side != Side::sell) {
        return false;
    }
    const auto store = field<std::uint16_t>(request.store_row, 4);
    const auto currency = field<std::uint16_t>(request.store_row, 0x12);
    if (store != field<std::uint16_t>(request.stock, 8) || currency == invalid_ordinal ||
        field<std::uint8_t>(request.store_row, 0xe) != 1 ||
        !field<std::uint8_t>(request.stock, buy ? 0x36 : 0x35)) {
        return false;
    }
    const auto reference = field<const void*>(request.stock, 0x38);
    const auto item = field<std::uint16_t>(request.item_row, 4);
    if (!reference || item != field<std::uint16_t>(reference, 0x50) || item == invalid_ordinal) {
        return false;
    }
    const auto territory = territory_at(image, request.stage_position);
    if (territory == invalid_ordinal) {
        return false;
    }
    const auto components = field<const void*>(request.player, 0x68);
    const auto market = components ? field<const void*>(components, 0xd0) : nullptr;
    if (!market) {
        return false;
    }
    using Multiplier = std::int64_t (*)(const void*, std::uint16_t, std::uint16_t, std::uint16_t, bool);
    const auto multiplier = callable<Multiplier>(image, game_address(GameAddress::price_multiplier))(market, territory, store, item, buy);
    ItemDescriptor descriptor{};
    std::int64_t amount = 0;
    bool quoted;
    if (buy) {
        using CreateFromStock = ItemDescriptor* (*)(const void*, ItemDescriptor*);
        callable<CreateFromStock>(image, game_address(GameAddress::descriptor_from_stock))(request.stock, &descriptor);
        using Buy = bool (*)(std::int64_t, std::uint16_t, std::uint16_t, std::uint8_t,
                             std::int64_t, std::int64_t, const ItemDescriptor*, std::int64_t*);
        const auto item_key = static_cast<std::int64_t>(field<std::int32_t>(request.item_row, 0));
        const auto subtype = field<std::uint8_t>(reference, 0x78);
        quoted = callable<Buy>(image, game_address(GameAddress::quote_buy))(item_key, territory, store, subtype, item_key,
                                              multiplier, &descriptor, &amount);
    } else {
        using CreateFromOrdinal = ItemDescriptor* (*)(ItemDescriptor*, const std::uint16_t*, std::uint64_t);
        callable<CreateFromOrdinal>(image, game_address(GameAddress::descriptor_from_ordinal))(&descriptor, &item, 1);
        using Sell = bool (*)(std::int64_t*, std::uint16_t, const ItemDescriptor*, std::uint16_t,
                              std::int64_t, std::int64_t*);
        quoted = callable<Sell>(image, game_address(GameAddress::quote_sell))(&amount, territory, &descriptor, store, multiplier, &amount);
    }
    callable<void (*)(ItemDescriptor*)>(image, game_address(GameAddress::destroy_descriptor))(&descriptor);
    if (!quoted) {
        return false;
    }

    std::optional<std::uint32_t> units;
    if (buy) {
        const auto owner = live_store(market, field<std::uint16_t>(request.store_row, 0));
        if (!owner || store != field<std::uint16_t>(owner, 8)) {
            return false;
        }
        using FindLiveItem = const void* (*)(const void*, const void*);
        const auto live_item = callable<FindLiveItem>(image, game_address(GameAddress::find_live_item))(owner, request.stock);
        if (!live_item) {
            return false;
        }
        const auto live_stock = field<const void*>(live_item, 8);
        const auto live_reference = field<const void*>(live_stock, 0x38);
        if (store != field<std::uint16_t>(live_stock, 8) ||
            field<std::uint32_t>(live_stock, 0x28) != field<std::uint32_t>(request.stock, 0x28) ||
            !field<std::uint8_t>(live_stock, 0x36) || item != field<std::uint16_t>(live_reference, 0x50)) {
            return false;
        }
        const auto capacity = field<std::uint64_t>(live_item, 0x30);
        const auto bought = field<std::int64_t>(live_item, 0x28);
        if (capacity > unlimited_units || bought < 0) {
            return false;
        }
        if (capacity != unlimited_units) {
            units = static_cast<std::uint32_t>(std::max<std::int64_t>(
                static_cast<std::int64_t>(capacity) - bought, 0));
        }
    }

    std::optional<std::int64_t> over_limit_amount;
    const auto threshold = field<std::uint32_t>(request.stock, 0x24);
    if (threshold != unlimited_units) {
        using MarketCounter = std::int64_t (*)(const void*, const void*);
        const auto counter = callable<MarketCounter>(image, game_address(GameAddress::market_counter))(request.player, request.stock);
        if (counter < 0) {
            return false;
        }
        const auto remaining = std::max<std::int64_t>(static_cast<std::int64_t>(threshold) - counter, 0);
        if (!buy) {
            units = static_cast<std::uint32_t>(remaining);
        }
        const bool adjust_card = remaining == 0 &&
            field<std::uint32_t>(request.stock, 0x28) < field<std::uint32_t>(request.store_row, 0x58);
        if ((!buy || adjust_card) && field<std::uint8_t>(image, post_quote_enabled)) {
            using ApplyMultiplier = std::int64_t (*)(std::int64_t, std::int64_t);
            const auto adjusted = callable<ApplyMultiplier>(image, game_address(GameAddress::adjust_price))(
                amount, field<std::int32_t>(image, post_quote_rate));
            if (!buy) {
                over_limit_amount = adjusted;
            }
            if (adjust_card) {
                amount = adjusted;
            }
        }
    }
    quote = MapQuote{amount, currency, territory, units, over_limit_amount};
    return true;
}

}  // namespace trade_map
