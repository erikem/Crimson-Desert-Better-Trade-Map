#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace trade_map {

enum class Side : std::uint8_t { sell, buy };

struct MapQuoteRequest {
    const void* player;
    const void* stock;
    const void* store_row;
    const void* item_row;
    std::array<float, 3> stage_position;
    Side side;
};

struct MapQuote {
    std::int64_t amount;
    std::uint16_t currency;
    std::uint16_t territory;
    std::optional<std::uint32_t> units;
    std::optional<std::int64_t> over_limit_amount;
};

// The caller must verify the executable hash, own the live game objects and run
// on the same thread and in the same game context as the native map row builder.
[[nodiscard]] bool query_map_quote(const std::byte* image, const MapQuoteRequest& request, MapQuote& quote);

}  // namespace trade_map
