#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>

namespace trade_map {

enum class GameAddress : std::size_t {
#define BTM_ADDRESS(name) name,
#include "game_address_names.inc"
#undef BTM_ADDRESS
    count
};

const std::uint32_t& game_address_ref(GameAddress id);
inline std::uint32_t game_address(GameAddress id) { return game_address_ref(id); }

bool resolve_game_addresses(const std::filesystem::path& executable, const std::filesystem::path& cache,
                            const std::byte* loaded_image);

}  // namespace trade_map
