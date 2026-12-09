#pragma once

#include <array>
#include <string>

namespace trade_map {

constexpr unsigned trade_language_count = 8;
constexpr unsigned default_trade_hotkey = 0x7b;  // F12

constexpr unsigned min_trade_font = 12;
constexpr unsigned max_trade_font = 18;
constexpr unsigned trade_font_count = max_trade_font - min_trade_font + 1;

struct TradeSettings {
    std::array<unsigned, 4> fonts{15, 15, 15, 15};
    unsigned medals = 1;
    unsigned tabs = 15;
    bool reveal_posts = false;
    bool restrict_unavailable = true;
    unsigned language = 0;
    unsigned hotkey = default_trade_hotkey;

    bool shows(unsigned tab) const {
        return tab == 5 || (tab < 4 && (tabs & (1u << tab)) != 0);
    }
};

bool valid_trade_hotkey(unsigned key);
std::string trade_hotkey_name(unsigned key);
bool load_trade_settings(TradeSettings& settings);
bool save_trade_settings(const TradeSettings& settings);

}  // namespace trade_map
