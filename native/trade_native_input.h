#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace trade_map {

using NativeRect = std::array<float, 4>;

struct NativeFilterHit {
    NativeRect bounds;
    std::uint16_t item;
    std::uint8_t side;
};

enum class NativeAction : std::uint8_t {
    minimize, section, cargo_filter, cargo_icon, cargo_page, wagon_menu, wagon_option, clear_search,
    settings_open, settings_minimize, settings_cancel, settings_apply,
    font_smaller, font_larger, font_reset, medals_set, medals_reset, tabs_toggle, tabs_reset,
    reveal_toggle, select_all, select_side, selected_only, stock_filter, availability_toggle, hide_unavailable, both_ways_only, profit_route,
    language_prev, language_next, language_reset, hotkey_listen, hotkey_received, post_filter, unpacked_icon, search_separator, filter_menu_toggle, filter_menu_close
};

struct NativeActionHit {
    NativeRect bounds;
    NativeAction action;
    std::uint32_t value;
};

struct NativePanelFrame {
    NativeRect viewport;
    NativeRect panel;
    NativeRect header;
    NativeRect resize;
    NativeRect search;
    NativeRect clear;
    NativeRect track;
    NativeRect profit_heading;
    unsigned locale = 0;
    bool search_focused = false;
    NativeRect filter_button{};
    NativeRect filter_menu{};
    std::vector<NativeActionHit> filter_actions;
    NativeRect settings{};
    NativeRect settings_header{};
    std::vector<NativeFilterHit> filters;
    std::vector<NativeActionHit> actions;
    std::vector<NativeActionHit> post_actions;
    std::vector<NativeActionHit> settings_actions;
    std::size_t first_row;
    std::size_t max_first_row;
};

void set_trade_hotkey(unsigned key);
void set_trade_hotkey_capture(bool enabled);
bool trade_hotkey_capture_active();
bool native_search_pointer_active();
bool native_panel_pointer_active();
void bind_native_trade_input(const std::byte* image, const void* map);
std::shared_ptr<const NativePanelFrame> native_panel_frame();
void show_native_tooltip(std::string text, float left_fraction, float top_fraction);
void move_native_panel(float left_fraction, float top_fraction);
void move_native_settings(float left_fraction, float top_fraction);
void resize_native_panel(float css_width, float css_height);
void scroll_native_panel(int rows);
void seek_native_panel(float fraction);
void invoke_native_panel_action(NativeAction action, std::uint32_t value);

}  // namespace trade_map
