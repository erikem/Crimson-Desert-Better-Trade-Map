#pragma once

#include <cstdint>

namespace trade_map {

constexpr std::uint32_t bridge_magic = 0x42544d31;
constexpr std::uint32_t bridge_version = 1;
constexpr std::uint32_t bridge_capacity = 876;
enum BridgeState : long { idle, submitted, processing, complete, rejected, startup_error };

struct BridgeRow {
    std::uint16_t store;
    std::uint16_t item;
    std::uint16_t stage;
    std::uint16_t stock_index;
    std::uint8_t side;
    std::uint8_t available;
    std::uint16_t currency;
    std::uint16_t territory;
    std::uint16_t reserved;
    std::int64_t amount;
};

struct BridgeBuffer {
    std::uint32_t magic;
    std::uint32_t version;
    volatile long state;
    std::uint32_t count;
    std::uint64_t player;
    std::uint64_t knowledge_levels;
    BridgeRow rows[bridge_capacity];
};

static_assert(sizeof(BridgeRow) == 24);
static_assert(sizeof(BridgeBuffer) == 32 + 24 * bridge_capacity);

}  // namespace trade_map
