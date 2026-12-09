#pragma once

#include "trade_settings.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace trade_map {

struct LocalizedTradeItem {
    std::string name;
    std::array<std::size_t, trade_font_count> widths{};
};

std::vector<std::string_view> trade_search_terms(std::string_view query);
bool load_trade_locale(const std::filesystem::path& file);
std::string_view trade_locale_binding(std::string_view widget);
const std::string& trade_locale_text(std::string_view key, unsigned language);
const LocalizedTradeItem* trade_localized_item(std::uint32_t id, unsigned language);
std::optional<std::uint32_t> trade_packed_id(std::uint32_t raw_id);
const std::string& trade_unpacked_name(std::uint32_t packed_id, unsigned language);
std::string normalize_trade_search(std::string_view text);

}  // namespace trade_map
