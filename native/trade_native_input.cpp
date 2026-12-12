#include "trade_native_input.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "trade_view.h"
#include "trade_locale.h"
#include "trade_settings.h"
#include "game_addresses.h"

#include <algorithm>
#include <cmath>
#include <charconv>
#include <cstring>
#include <iterator>
#include <limits>
#include <mutex>
#include <numeric>
#include <span>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace trade_map {
namespace {

const auto& widget_vtable = game_address_ref(GameAddress::widget_vtable);
const auto& add_style_class = game_address_ref(GameAddress::add_style_class);
const auto& remove_style_class = game_address_ref(GameAddress::remove_style_class);
const auto& order_style_classes = game_address_ref(GameAddress::order_style_classes);
const auto& apply_style = game_address_ref(GameAddress::apply_style);
constexpr std::string_view panel_id = "BtmNativePanel";
constexpr std::string_view filter_prefix = "BtmNativeFilter_";
constexpr std::string_view row_prefix = "BtmNativeRow_";
constexpr std::array<std::string_view, 5> axes{"X", "Y", "W", "H", "Scroll"};
constexpr std::size_t stock_source_count = 4;
constexpr int unpacked_section = 3;
constexpr float post_filter_width = 15;
constexpr float post_filter_height = 13;
constexpr float post_filter_gap = 4;
constexpr int panel_min_width = 500;
constexpr int full_table_width = 540;
constexpr int table_width_step = 10;
constexpr int compact_table_steps = (full_table_width - panel_min_width) / table_width_step;
constexpr int panel_max_width = 820;
constexpr int initial_panel_width = 736;
constexpr int panel_width_step = 2;
constexpr std::array<std::size_t, 5> axis_sizes{
    257, 257, (panel_max_width - panel_min_width) / panel_width_step + 1, 181, 101};
constexpr float initial_height = 446;
constexpr float row_height = 35;
constexpr float rows_inset = 190;
constexpr std::size_t max_cargo_slots = 19;
constexpr std::size_t price_width_step = 2;
constexpr std::size_t price_text_inset = 2;
constexpr std::size_t unit_column_spacing = 23;
constexpr float price_block_inset = 80;
constexpr float price_medal_gutter = 17;
constexpr std::size_t price_route_gutter_units = 10;
constexpr std::size_t map_tab_offset = 0xc58;
constexpr std::array font_roles{"Table", "Search", "Title", "Window", "Quantity", "SearchPlaceholder"};
constexpr std::array<unsigned, 6> role_font_index{1, 3, 2, 2, 2, 3};
constexpr std::size_t search_role = 1;
constexpr unsigned first_font_style = min_trade_font - 3;
constexpr unsigned last_font_style = max_trade_font + 2;
constexpr std::array font_role_offset{0, 0, 2, 0, -3, 0};

struct SettingsWindow {
    TradeSettings saved;
    TradeSettings draft;
    bool open = false;
    bool minimized = false;
    bool save_error = false;
    std::array<int, 2> position{-1, -1};

    const TradeSettings& preview() const { return open ? draft : saved; }
};

struct TooltipRequest {
    std::string text;
    std::array<int, 2> position{};
    ULONGLONG expires = 0;
};

struct Requests {
    TooltipRequest tooltip;
    std::array<int, 4> geometry{-1, -1, -1, -1};
    std::array<int, 2> settings_position{-1, -1};
    int scroll = 0;
    float seek = -1;
    std::vector<std::pair<NativeAction, std::uint32_t>> actions;
};

std::mutex panel_mutex;
Requests requests;
std::shared_ptr<const NativePanelFrame> published_frame;
SettingsWindow settings;

struct WidgetList {
    const void* const* entries;
    std::uint32_t count;
    std::uint32_t capacity;
};

struct FilterControl {
    std::uint32_t item_id;
    std::uint8_t side;
};

struct FilterControlWidget {
    const void* widget;
    const void* indicator;
    const void* disabled;
    std::uint16_t item;
    std::uint8_t side;
    bool checked = false;
    bool enabled;
};

struct SearchRow {
    const void* widget;
    const void* name_cell;
    const void* name;
    std::size_t name_stop = stock_source_count + 1;
    std::string normalized_name;
    std::vector<FilterControlWidget> controls;
    bool visible;
    bool light;
    std::uint16_t item;
    std::uint32_t item_id;
    std::array<bool, 2> sides;
    const void* profit;
    std::optional<std::int64_t> shown_profit;
    bool profit_active = false;
    unsigned table_width = 0;
    struct StockSource {
        const void* amount;
        std::int64_t quantity = 0;
    };
    std::array<StockSource, stock_source_count> sources;
};

struct StyleClasses {
    const std::uint32_t* entries;
    std::uint32_t count;
    std::uint32_t capacity;
};

template <typename T>
T field(const void* object, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const std::byte*>(object) + offset, sizeof(value));
    return value;
}

std::string_view widget_name(const void* widget) {
    const auto name = field<const char*>(widget, 0x108);
    return name ? std::string_view(name) : std::string_view{};
}

std::span<const void* const> children(const void* widget) {
    const auto list = field<WidgetList>(widget, 0x40);
    if (list.count > list.capacity || (!list.entries && list.count)) {
        OutputDebugStringW(L"Better Trade Map: TRADE_NATIVE_WIDGET_LIST_INVALID");
        return {};
    }
    return {list.entries, list.count};
}

bool decode_filter(std::string_view name, FilterControl& filter) {
    if (!name.starts_with(filter_prefix)) {
        return false;
    }
    name.remove_prefix(filter_prefix.size());
    const auto separator = name.find('_');
    if (separator == std::string_view::npos) {
        return false;
    }
    const auto item = name.substr(0, separator);
    const auto direction = name.substr(separator + 1);
    const auto result = std::from_chars(item.data(), item.data() + item.size(), filter.item_id);
    if (result.ec != std::errc{} || result.ptr != item.data() + item.size() ||
        (direction != "Buy" && direction != "Sell")) {
        return false;
    }
    filter.side = direction == "Buy" ? 1 : 0;
    return true;
}

void* widget_style(const void* widget) {
    const auto style = field<void*>(widget, 0x20);
    return style && field<const void*>(style, 0) == widget ? style : nullptr;
}

bool has_style_class(const void* widget, std::uint32_t class_id) {
    const auto style = widget_style(widget);
    const auto storage = style ? field<const void*>(style, 8) : nullptr;
    if (!storage) {
        return false;
    }
    const auto list = field<StyleClasses>(storage, 0);
    const std::span classes(list.entries, list.count);
    return std::ranges::find(classes, class_id) != classes.end();
}

const void* named_child(const void* widget, std::string_view name) {
    const auto list = children(widget);
    const auto match = std::ranges::find_if(list, [&](const void* child) { return widget_name(child) == name; });
    return match == list.end() ? nullptr : *match;
}

bool read_class(const void* marker, std::uint32_t& value) {
    const auto style = marker ? widget_style(marker) : nullptr;
    const auto storage = style ? field<const void*>(style, 8) : nullptr;
    if (!storage) {
        return false;
    }
    const auto classes = field<StyleClasses>(storage, 0);
    if (!classes.entries || classes.count != 1 || classes.count > classes.capacity) {
        return false;
    }
    value = classes.entries[0];
    return true;
}

bool change_style_class(const std::byte* image, void* classes, std::uint32_t class_id, bool enabled) {
    if (enabled) {
        using Add = bool (*)(void*, const std::uint32_t*);
        return reinterpret_cast<Add>(image + add_style_class)(classes, &class_id);
    }
    using Remove = int (*)(void*, const std::uint32_t*);
    return reinterpret_cast<Remove>(image + remove_style_class)(classes, &class_id) != -1;
}

bool set_style_class(const std::byte* image, const void* widget, std::uint32_t class_id, bool enabled) {
    const auto style = widget_style(widget);
    const auto classes = style ? field<void*>(style, 8) : nullptr;
    if (!classes) {
        OutputDebugStringW(L"Better Trade Map: TRADE_NATIVE_WIDGET_STYLE_INVALID");
        return false;
    }
    if (change_style_class(image, classes, class_id, enabled)) {
        if (enabled) {
            reinterpret_cast<void (*)(void*)>(image + order_style_classes)(classes);
        }
        reinterpret_cast<void (*)(void*)>(image + apply_style)(style);
    }
    return true;
}

struct Panel {
    const void* viewport = nullptr;
    const void* panel = nullptr;
    const void* contents = nullptr;
    const void* list = nullptr;
    const void* header = nullptr;
    const void* minimize = nullptr;
    const void* minimize_stroke = nullptr;
    const void* gear = nullptr;
    const void* settings_window = nullptr;
    const void* tooltip = nullptr;
    const void* tooltip_caption = nullptr;
    const void* profit_heading = nullptr;
    std::array<int, 2> tooltip_position{-1, -1};
    std::string tooltip_text;
    bool tooltip_visible = false;
    std::array<std::uint32_t, compact_table_steps + 1> table_width_classes{};
    std::array<std::uint32_t, stock_source_count + 1> name_stop_classes{};
    unsigned heading_table_width = 0;
    const void* settings_header = nullptr;
    std::array<int, 2> applied_settings_position{-1, -1};
    const void* settings_body = nullptr;
    const void* settings_minimize = nullptr;
    const void* settings_expand_stroke = nullptr;
    const void* settings_cancel = nullptr;
    const void* settings_error = nullptr;
    const void* reveal_mark = nullptr;
    const void* availability_mark = nullptr;
    std::vector<std::tuple<const void*, NativeAction, unsigned>> settings_controls;
    std::array<const void*, 4> font_values{};
    std::array<unsigned, 4> settings_displayed_fonts{};
    std::array<const void*, 4> medal_marks{};
    std::array<const void*, 4> tab_marks{};
    std::array<std::uint32_t, last_font_style - first_font_style + 1> font_classes{};
    std::uint32_t font_text_class = 0;
    std::array<std::uint32_t, font_roles.size()> font_role_classes{};
    std::array<std::vector<const void*>, role_font_index.size()> font_widgets;
    std::array<unsigned, role_font_index.size()> applied_fonts{15, 15, 17, 15, 12, 15};
    struct LocalizedWidget {
        const void* widget;
        std::string_view key;
    };
    std::array<std::uint32_t, trade_language_count> locale_classes{};
    std::vector<LocalizedWidget> localized_widgets;
    unsigned locale = 0;
    bool locale_initialized = false;
    unsigned applied_editor_locale = trade_language_count;
    const void* search_placeholder = nullptr;
    const void* settings_hotkey = nullptr;
    const void* settings_language_value = nullptr;
    std::string hotkey_caption;
    const void* search_editor_widget = nullptr;
    unsigned applied_editor_font = 0;
    const void* resize = nullptr;
    const void* search = nullptr;
    const void* search_clear = nullptr;
    const void* clear = nullptr;
    const void* set_all = nullptr;
    const void* goods_table = nullptr;
    const void* filter_button = nullptr;
    const void* filter_menu = nullptr;
    std::array<const void*, stock_source_count + 3> filter_options{};
    std::array<const void*, stock_source_count + 3> filter_indicators{};
    std::uint32_t filter_on_class = 0;
    std::uint32_t filter_menu_above_class = 0;
    std::uint32_t row_light_class = 0;
    bool filter_menu_open = false;
    std::array<const void*, 2> headings{};
    std::array<const void*, stock_source_count> stock_headings{};
    std::array<const void*, stock_source_count> stock_heading_icons{};
    std::uint32_t stock_active_class = 0;
    std::bitset<stock_source_count> stock_filters;
    std::uint32_t price_compact = 0;
    std::uint32_t price_route_class = 0;
    std::uint32_t price_route_edge_class = 0;
    std::uint32_t profit_active_class = 0;
    std::bitset<65536> shown_routes;
    bool selected_only = false;
    bool hide_unavailable = true;
    bool both_ways_only = false;
    std::shared_ptr<const TradeCargo> stock_snapshot;
    std::optional<std::uint32_t> stock_wagon;
    std::unordered_map<std::uint16_t, std::array<std::int64_t, stock_source_count>> stock_totals;
    const void* track = nullptr;
    const void* thumb = nullptr;
    const void* empty = nullptr;
    std::uint32_t hidden = 0;
    std::uint32_t minimized_class = 0;
    std::uint32_t expanded_class = 0;
    std::uint32_t wagon_class = 0;
    std::uint32_t active_class = 0;
    std::array<const void*, stock_source_count> tabs{};
    std::array<const void*, stock_source_count> tab_frames{};
    std::array<const void*, 3> bulk{};
    std::array<const void*, 3> wagon_options{};
    std::array<const void*, 3> wagon_option_names{};
    std::array<const void*, 3> wagon_option_indicators{};
    const void* cargo = nullptr;
    const void* strip = nullptr;
    const void* cargo_status = nullptr;
    const void* previous = nullptr;
    const void* next = nullptr;
    const void* wagon_selector = nullptr;
    const void* wagon_name = nullptr;
    const void* wagon_menu = nullptr;
    const void* wagon_pages = nullptr;
    const void* wagon_previous = nullptr;
    const void* wagon_next = nullptr;
    std::array<std::uint32_t, max_cargo_slots> icon_classes{};
    struct Icon {
        const void* widget;
        const void* quantity;
        const void* packaged_icon;
        const void* unpacked_icon;
        std::uint32_t packed_id;
        std::uint16_t item;
        bool shows_unpacked = false;
        int position = -1;
        std::int64_t shown_quantity = 0;
    };
    std::vector<Icon> icons;
    std::unordered_map<const void*, std::string> text;
    int section = -1;
    std::size_t cargo_page = 0;
    std::size_t wagon_page = 0;
    std::optional<std::uint32_t> wagon;
    bool wagon_menu_open = false;
    bool minimized = false;
    const void* labels = nullptr;
    std::array<std::uint32_t, 3> medal_classes{};
    std::array<std::uint32_t, 520> label_width_classes{};
    std::array<std::uint32_t, 144> amount_width_classes{};
    std::array<std::uint32_t, 96> unit_width_classes{};
    std::array<std::array<std::size_t, 10>, trade_font_count> digit_advances{};
    struct PriceRow {
        const void* widget;
        const void* content;
        const void* route_icon;
        const void* name;
        const void* amount;
        const void* units;
        const void* currency;
        const void* unit_icon;
        const void* medal;
        const void* icon;
        std::array<const void*, 3> ranks;
        std::uint32_t item_id;
        unsigned locale = 0;
        std::optional<TradePrice> price;
        std::size_t amount_width = 0;
        std::size_t applied_amount_width = 0;
        std::size_t unit_width = 0;
        std::size_t applied_unit_width = 0;
        unsigned font = 0;
        unsigned shown_medal = 0;
        bool marked = false;
        bool route_icon_at_edge = false;
        bool route_gutter = false;
        bool compact = false;
        bool visible = false;
    };
    struct PostLabel {
        const void* widget;
        const void* anchor;
        const void* filter;
        bool filter_visible = false;
        std::unordered_map<std::uint32_t, PriceRow> rows;
        std::array<int, 2> applied{-1, -1};
        int applied_width = -1;
        std::size_t active_rows = 0;
        bool compact = false;
    };
    std::unordered_map<std::uint16_t, PostLabel> posts;
    std::array<std::vector<std::uint32_t>, 5> classes;
    std::array<int, 5> applied{-1, -1, -1, -1, -1};
    std::vector<SearchRow> rows;
    std::string query;
    std::string search_text;
    std::size_t first_row = 0;
    bool empty_visible = false;
};

void collect_text_widgets(const void* widget, Panel& state, bool include_font_roles) {
    if (widget_name(widget) == "BtmNativeKeys") {
        return;
    }
    if (has_style_class(widget, state.locale_classes[0])) {
        state.localized_widgets.push_back({widget, trade_locale_binding(widget_name(widget))});
    }
    if (include_font_roles) {
        for (std::size_t group = 0; group < state.font_widgets.size(); ++group) {
            if (has_style_class(widget, state.font_role_classes[group])) {
                state.font_widgets[group].push_back(widget);
            }
        }
    }
    for (const auto child : children(widget)) {
        collect_text_widgets(child, state, include_font_roles);
    }
}

bool load_settings_window(const void* viewport, const void* panel, const void* keys, Panel& state) {
    state.gear = named_child(panel, "BtmNativeGear");
    state.settings_window = named_child(viewport, "BtmNativeSettings");
    state.tooltip = named_child(viewport, "BtmNativeTooltip");
    state.tooltip_caption = state.tooltip ? named_child(state.tooltip, "BtmNativeTooltipText") : nullptr;
    if (!state.gear || !state.settings_window || !state.tooltip_caption) {
        return false;
    }
    state.settings_body = named_child(state.settings_window, "BtmNativeSettingsBody");
    state.settings_header = named_child(state.settings_window, "BtmNativeSettingsHeader");
    state.settings_minimize = named_child(state.settings_window, "BtmNativeSettingsMinimize");
    state.settings_expand_stroke = state.settings_minimize ?
        named_child(state.settings_minimize, "BtmNativeSettingsMinimizeExpandStroke") : nullptr;
    state.settings_cancel = named_child(state.settings_window, "BtmNativeSettingsCancel");
    if (!state.settings_body || !state.settings_header || !state.settings_expand_stroke || !state.settings_cancel) {
        return false;
    }
    const auto body = state.settings_body;
    const auto add_control = [&](const std::string& name, NativeAction action, unsigned value = 0) {
        const auto widget = named_child(body, "BtmNativeSettings" + name);
        if (!widget) {
            return static_cast<const void*>(nullptr);
        }
        state.settings_controls.emplace_back(widget, action, value);
        return widget;
    };
    state.settings_error = named_child(body, "BtmNativeSettingsError");
    state.settings_hotkey = add_control("Hotkey", NativeAction::hotkey_listen);
    state.settings_language_value = named_child(state.settings_body, "BtmNativeSettingsLanguageValue");
    if (!state.settings_hotkey || !state.settings_language_value ||
        !add_control("LanguagePrev", NativeAction::language_prev) ||
        !add_control("LanguageNext", NativeAction::language_next) ||
        !add_control("LanguageReset", NativeAction::language_reset)) {
        return false;
    }
    const auto reveal = add_control("Reveal", NativeAction::reveal_toggle);
    state.reveal_mark = reveal ? named_child(reveal, "BtmNativeSettingsRevealMark") : nullptr;
    const auto availability = add_control("Availability", NativeAction::availability_toggle);
    state.availability_mark = availability ? named_child(availability, "BtmNativeSettingsAvailabilityMark") : nullptr;
    if (!state.settings_error || !state.reveal_mark || !state.availability_mark || !add_control("Discard", NativeAction::settings_cancel, 1) ||
        !add_control("Apply", NativeAction::settings_apply) || !add_control("MedalsReset", NativeAction::medals_reset) ||
        !add_control("TabsReset", NativeAction::tabs_reset)) {
        return false;
    }
    for (unsigned index = 0; index < state.font_values.size(); ++index) {
        const auto suffix = std::to_string(index);
        state.font_values[index] = named_child(body, "BtmNativeSettingsValue" + suffix);
        const auto medal = add_control("Medal" + suffix, NativeAction::medals_set, index);
        const auto tab = add_control("Tab" + suffix, NativeAction::tabs_toggle, index);
        if (!state.font_values[index] || !medal || !tab ||
            !add_control("Smaller" + suffix, NativeAction::font_smaller, index) ||
            !add_control("Larger" + suffix, NativeAction::font_larger, index) ||
            !add_control("FontReset" + suffix, NativeAction::font_reset, index)) {
            return false;
        }
        state.medal_marks[index] = named_child(medal, "BtmNativeSettingsMedalMark" + suffix);
        state.tab_marks[index] = named_child(tab, "BtmNativeSettingsTabMark" + suffix);
        if (!state.medal_marks[index] || !state.tab_marks[index]) {
            return false;
        }
    }
    for (unsigned index = 0; index < state.font_classes.size(); ++index) {
        if (!read_class(named_child(keys, "BtmNativeFontSize" + std::to_string(index + first_font_style)),
                        state.font_classes[index])) {
            return false;
        }
    }
    if (!read_class(named_child(keys, "BtmNativeFontTextClass"), state.font_text_class)) {
        return false;
    }
    for (std::size_t index = 0; index < font_roles.size(); ++index) {
        if (!read_class(named_child(keys, std::string("BtmNativeFontRole") + font_roles[index]),
                        state.font_role_classes[index])) {
            return false;
        }
    }
    for (unsigned index = 0; index < state.locale_classes.size(); ++index) {
        if (!read_class(named_child(keys, "BtmNativeLocaleKey" + std::to_string(index)), state.locale_classes[index])) {
            return false;
        }
    }
    collect_text_widgets(panel, state, true);
    collect_text_widgets(state.settings_window, state, false);
    collect_text_widgets(state.tooltip, state, false);
    return std::ranges::none_of(state.font_widgets, [](const auto& widgets) { return widgets.empty(); });
}

bool set_font(const std::byte* image, const Panel& state, const void* widget, unsigned from, unsigned to) {
    return (!from || set_style_class(image, widget, state.font_classes[from - first_font_style], false)) &&
        set_style_class(image, widget, state.font_classes[to - first_font_style], true);
}

void publish(std::shared_ptr<const NativePanelFrame> frame) {
    std::scoped_lock lock(panel_mutex);
    published_frame = std::move(frame);
}

bool load_panel(const std::byte* image, const void* viewport, const void* panel, Panel& state) {
    const auto view = trade_view();
    state.viewport = viewport;
    state.panel = panel;
    state.header = named_child(panel, "BtmNativeHeader");
    state.labels = named_child(viewport, "BtmNativeLabels");
    state.minimize = named_child(panel, "BtmNativeMinimize");
    state.minimize_stroke = state.minimize ? named_child(state.minimize, "BtmNativeMinimizeExpandStroke") : nullptr;
    state.contents = named_child(panel, "BtmNativeContents");
    const auto keys = named_child(panel, "BtmNativeKeys");
    if (!state.header || !state.labels || !state.minimize_stroke || !state.contents || !keys ||
        !read_class(named_child(keys, "BtmNativeHidden"), state.hidden) ||
        !read_class(named_child(keys, "BtmNativeMinimizedClass"), state.minimized_class) ||
        !read_class(named_child(keys, "BtmNativeCargoExpandedClass"), state.expanded_class) ||
        !read_class(named_child(keys, "BtmNativeCargoWagonClass"), state.wagon_class) ||
        !read_class(named_child(keys, "BtmNativeCargoActiveClass"), state.active_class)) {
        return false;
    }
    if (!load_settings_window(viewport, panel, keys, state)) {
        return false;
    }
    state.list = named_child(state.contents, "BtmNativeList");
    state.cargo = named_child(state.contents, "BtmNativeCargo");
    state.resize = named_child(state.contents, "BtmNativeResize");
    if (!state.list || !state.cargo || !state.resize) {
        return false;
    }
    const auto clip = named_child(state.list, "BtmNativeSearchClip");
    state.search = clip ? named_child(clip, "BtmNativeSearch") : nullptr;
    state.search_placeholder = named_child(state.list, "BtmNativeSearchPlaceholder");
    if (!state.search_placeholder) {
        return false;
    }
    state.search_clear = named_child(state.list, "BtmNativeSearchClear");
    state.clear = named_child(state.list, "BtmNativeClear");
    state.set_all = named_child(state.list, "BtmNativeSetAll");
    state.filter_button = named_child(state.list, "BtmNativeFilterMenuButton");
    state.filter_menu = named_child(state.list, "BtmNativeFilterMenu");
    state.goods_table = named_child(state.list, "BtmNativeGoodsTable");
    if (!state.goods_table || !state.filter_menu || !state.filter_button ||
        !read_class(named_child(keys, "BtmNativeFilterOnKey"), state.filter_on_class) ||
        !read_class(named_child(keys, "BtmNativeFilterMenuAboveKey"), state.filter_menu_above_class) ||
        !read_class(named_child(keys, "BtmNativeRowLightKey"), state.row_light_class)) {
        return false;
    }
    for (unsigned index = 0; index < state.filter_options.size(); ++index) {
        const auto number = std::to_string(index);
        auto& option = state.filter_options[index];
        option = named_child(state.filter_menu, "BtmNativeFilterMenuOption" + number);
        state.filter_indicators[index] = option ? named_child(option, "BtmNativeFilterMenuIndicator" + number) : nullptr;
        if (!state.filter_indicators[index]) {
            return false;
        }
    }
    for (std::size_t index = 0; index < state.name_stop_classes.size(); ++index) {
        if (!read_class(named_child(keys, "BtmNativeNameStopKey" + std::to_string(index)), state.name_stop_classes[index])) {
            return false;
        }
    }
    state.profit_heading = named_child(state.goods_table, "BtmNativeHeadingProfit");
    if (!state.profit_heading) {
        return false;
    }
    for (unsigned index = 0; index < state.table_width_classes.size(); ++index) {
        if (!read_class(named_child(keys, "BtmNativeTableWidthKey" + std::to_string(index)),
                        state.table_width_classes[index])) {
            return false;
        }
    }
    state.headings = {named_child(state.goods_table, "BtmNativeHeadingSell"), named_child(state.goods_table, "BtmNativeHeadingBuy")};
    state.track = named_child(state.goods_table, "BtmNativeTrack");
    state.empty = named_child(state.goods_table, "BtmNativeEmpty");
    const auto body = named_child(state.goods_table, "BtmNativeRows");
    const auto strip = named_child(state.cargo, "BtmNativeCargoStrip");
    if (!strip) {
        return false;
    }
    state.strip = strip;
    state.cargo_status = named_child(strip, "BtmNativeCargoStatus");
    state.previous = named_child(strip, "BtmNativeCargoPrevious");
    state.next = named_child(strip, "BtmNativeCargoNext");
    state.wagon_selector = named_child(state.cargo, "BtmNativeWagonSelector");
    state.wagon_name = state.wagon_selector ? named_child(state.wagon_selector, "BtmNativeWagonName") : nullptr;
    state.wagon_menu = named_child(state.cargo, "BtmNativeWagonMenu");
    if (!state.search || !state.search_clear || !state.clear || !state.track || !state.empty || !body ||
        !state.cargo_status || !state.previous || !state.next || !state.wagon_name || !state.wagon_menu ||
        !state.set_all || !state.headings[0] || !state.headings[1] ||
        !read_class(named_child(keys, "BtmNativeStockFilterActiveClass"), state.stock_active_class) ||
        !read_class(named_child(keys, "BtmNativePriceCompactClass"), state.price_compact) ||
        !read_class(named_child(keys, "BtmNativePriceRouteClass"), state.price_route_class) ||
        !read_class(named_child(keys, "BtmNativePriceRouteEdgeClass"), state.price_route_edge_class) ||
        !read_class(named_child(keys, "BtmNativeProfitActiveClass"), state.profit_active_class)) {
        return false;
    }
    state.wagon_pages = named_child(state.wagon_menu, "BtmNativeWagonPages");
    if (!state.wagon_pages) {
        return false;
    }
    state.wagon_previous = named_child(state.wagon_pages, "BtmNativeWagonPrevious");
    state.wagon_next = named_child(state.wagon_pages, "BtmNativeWagonNext");
    if (!state.wagon_previous || !state.wagon_next) {
        return false;
    }
    for (std::size_t index = 0; index < state.tabs.size(); ++index) {
        const auto suffix = std::to_string(index);
        state.stock_headings[index] = named_child(state.goods_table, "BtmNativeStockHeading" + suffix);
        state.stock_heading_icons[index] = state.stock_headings[index]
            ? named_child(state.stock_headings[index], "BtmNativeStockHeadingIcon" + suffix) : nullptr;
        if (!state.stock_heading_icons[index]) {
            return false;
        }
        state.tabs[index] = named_child(state.contents, "BtmNativeCargoTab" + suffix);
        state.tab_frames[index] = state.tabs[index] ? named_child(state.tabs[index], "BtmNativeCargoTabFrame" + suffix) : nullptr;
        if (!state.tab_frames[index]) {
            return false;
        }
    }
    for (std::size_t index = 0; index < state.bulk.size(); ++index) {
        const auto suffix = std::to_string(index);
        state.bulk[index] = named_child(state.cargo, "BtmNativeCargoApply" + suffix);
        state.wagon_options[index] = named_child(state.wagon_menu, "BtmNativeWagonOption" + suffix);
        if (!state.bulk[index] || !state.wagon_options[index]) {
            return false;
        }
        state.wagon_option_names[index] = named_child(state.wagon_options[index], "BtmNativeWagonOptionName" + suffix);
        state.wagon_option_indicators[index] = named_child(state.wagon_options[index], "BtmNativeWagonOptionIndicator" + suffix);
        if (!state.wagon_option_names[index] || !state.wagon_option_indicators[index]) {
            return false;
        }
    }
    for (std::size_t index = 0; index < state.icon_classes.size(); ++index) {
        if (!read_class(named_child(keys, "BtmNativeCargoIconKey" + std::to_string(index)), state.icon_classes[index])) {
            return false;
        }
    }
    for (const auto& good : *view->goods) {
        const auto suffix = std::to_string(good.id);
        const auto icon = named_child(strip, "BtmNativeCargoIcon_" + suffix);
        const auto quantity = icon ? named_child(icon, "BtmNativeCargoCount_" + suffix) : nullptr;
        const auto packed = icon ? named_child(icon, "BtmNativeCargoTexture_" + suffix) : nullptr;
        const auto unpacked = icon ? named_child(icon, "BtmNativeUnpackedTexture_" + suffix) : nullptr;
        if (!quantity || !packed || !unpacked) {
            return false;
        }
        state.icons.push_back({icon, quantity, packed, unpacked, good.id, good.item});
    }
    const auto range = named_child(state.track, "BtmNativeThumbRange");
    state.thumb = range ? named_child(range, "BtmNativeThumb") : nullptr;
    if (!state.thumb) {
        return false;
    }
    for (std::size_t axis = 0; axis < axes.size(); ++axis) {
        state.classes[axis].resize(axis_sizes[axis]);
    }
    std::size_t key_count = 0;
    for (const auto key : children(keys)) {
        auto name = widget_name(key);
        constexpr std::string_view prefix = "BtmNativeKey";
        if (!name.starts_with(prefix)) {
            continue;
        }
        name.remove_prefix(prefix.size());
        for (std::size_t axis = 0; axis < axes.size(); ++axis) {
            if (!name.starts_with(axes[axis])) {
                continue;
            }
            const auto index_text = name.substr(axes[axis].size());
            std::size_t index = 0;
            const auto end = index_text.data() + index_text.size();
            const auto parsed = std::from_chars(index_text.data(), end, index);
            if (parsed.ec != std::errc{} || parsed.ptr != end || index >= axis_sizes[axis] ||
                !read_class(key, state.classes[axis][index])) {
                return false;
            }
            ++key_count;
            break;
        }
    }
    if (key_count != std::accumulate(axis_sizes.begin(), axis_sizes.end(), std::size_t{})) {
        return false;
    }
    constexpr std::array medals{"Gold", "Silver", "Bronze"};
    for (std::size_t index = 0; index < state.label_width_classes.size(); ++index) {
        if (!read_class(named_child(keys, "BtmNativePriceWidthKey" + std::to_string(index)),
                        state.label_width_classes[index])) {
            return false;
        }
    }
    for (std::size_t width = 1; width < state.amount_width_classes.size(); ++width) {
        if (!read_class(named_child(keys, "BtmNativePriceAmountWidthKey" + std::to_string(width)),
                        state.amount_width_classes[width])) {
            return false;
        }
    }
    for (std::size_t width = 1; width < state.unit_width_classes.size(); ++width) {
        if (!read_class(named_child(keys, "BtmNativePriceUnitWidthKey" + std::to_string(width)),
                        state.unit_width_classes[width])) {
            return false;
        }
    }
    constexpr std::string_view digit_prefix = "BtmNativePriceDigitAdvance";
    for (const auto key : children(keys)) {
        auto name = widget_name(key);
        if (!name.starts_with(digit_prefix)) {
            continue;
        }
        name.remove_prefix(digit_prefix.size());
        unsigned size = 0;
        if (name.size() < 6 || std::from_chars(name.data(), name.data() + 2, size).ptr != name.data() + 2 ||
            size < min_trade_font || size > max_trade_font || name[2] != '_' ||
            name[3] < '0' || name[3] > '9' || name[4] != '_') {
            return false;
        }
        auto& advance = state.digit_advances[size - min_trade_font][static_cast<std::size_t>(name[3] - '0')];
        const auto end = name.data() + name.size();
        const auto parsed = std::from_chars(name.data() + 5, end, advance);
        if (parsed.ec != std::errc{} || parsed.ptr != end || advance == 0) {
            return false;
        }
    }
    if (std::ranges::any_of(state.digit_advances, [](const auto& values) {
            return std::ranges::find(values, 0u) != values.end();
        })) {
        return false;
    }
    for (std::size_t index = 0; index < medals.size(); ++index) {
        if (!read_class(named_child(keys, std::string("BtmNativePrice") + medals[index] + "Key"),
                        state.medal_classes[index])) {
            return false;
        }
    }
    for (const auto anchor : children(state.labels)) {
        constexpr std::string_view prefix = "BtmNativePriceAnchor_";
        auto name = widget_name(anchor);
        if (!name.starts_with(prefix)) {
            return false;
        }
        name.remove_prefix(prefix.size());
        std::uint16_t store = 0;
        const auto end = name.data() + name.size();
        const auto parsed = std::from_chars(name.data(), end, store);
        if (parsed.ec != std::errc{} || parsed.ptr != end) {
            return false;
        }
        const auto widget = named_child(anchor, "BtmNativePricePost_" + std::to_string(store));
        const auto filter = named_child(anchor, "BtmNativePostFilter_" + std::to_string(store));
        if (!widget || !filter) {
            return false;
        }
        Panel::PostLabel post{widget, anchor, filter, false, {}};
        const auto price_prefix = std::string("BtmNativePriceRow_") + std::to_string(store) + "_";
        for (const auto row : children(widget)) {
            const auto id = std::string(widget_name(row));
            if (!id.starts_with(price_prefix)) {
                return false;
            }
            auto suffix = std::string_view(id).substr(price_prefix.size());
            const auto separator = suffix.find('_');
            if (separator == std::string_view::npos) {
                return false;
            }
            const auto direction = suffix.substr(separator + 1);
            std::uint32_t item_id = 0;
            const auto id_end = suffix.data() + separator;
            const auto item = std::from_chars(suffix.data(), id_end, item_id);
            const auto good = std::ranges::find(*view->goods, item_id, &TradeGood::id);
            const auto content = named_child(row, id + "Content");
            const auto route_icon = named_child(row, id + "RouteIcon");
            if (!content || !route_icon) {
                return false;
            }
            const auto amount_widget = named_child(content, id + "Amount");
            const auto units_widget = named_child(content, id + "Units");
            const auto currency_widget = named_child(content, id + "Currency");
            const auto unit_icon = named_child(content, id + "UnitIcon");
            const auto medal_widget = named_child(content, id + "Medal");
            std::array<const void*, 3> ranks{};
            if (medal_widget) {
                for (std::size_t rank = 0; rank < ranks.size(); ++rank) {
                    ranks[rank] = named_child(medal_widget, id + "Rank" + std::to_string(rank + 1));
                }
            }
            const auto icon_widget = named_child(content, id + "Icon");
            const auto name_widget = named_child(content, id + "Name");
            if (item.ec != std::errc{} || item.ptr != id_end || good == view->goods->end() ||
                (direction != "Buy" && direction != "Sell") || !amount_widget || !units_widget || !currency_widget || !unit_icon || !medal_widget ||
                !name_widget || !icon_widget || !trade_localized_item(item_id, 0) || std::ranges::find(ranks, nullptr) != ranks.end()) {
                return false;
            }
            const auto key = static_cast<std::uint32_t>(good->item) * 2 + (direction == "Buy");
            if (!post.rows.emplace(key, Panel::PriceRow{row, content, route_icon, name_widget, amount_widget, units_widget, currency_widget, unit_icon, medal_widget,
                                                       icon_widget, ranks, item_id, 0, std::nullopt}).second) {
                return false;
            }
        }
        if (post.rows.empty() || !state.posts.emplace(store, std::move(post)).second) {
            return false;
        }
    }
    if (state.posts.empty()) {
        return false;
    }
    for (const auto row : children(body)) {
        const auto name = widget_name(row);
        if (!name.starts_with(row_prefix)) {
            continue;
        }
        std::uint32_t item_id = 0;
        const auto item = name.substr(row_prefix.size());
        const auto end = item.data() + item.size();
        const auto parsed = std::from_chars(item.data(), end, item_id);
        const auto label = trade_localized_item(item_id, 0);
        const auto good = std::ranges::find(*view->goods, item_id, &TradeGood::id);
        if (parsed.ec != std::errc{} || parsed.ptr != end || !label || good == view->goods->end() ||
            field<const std::byte*>(row, 0) != image + widget_vtable) {
            return false;
        }
        SearchRow entry{};
        entry.widget = row;
        entry.name_cell = named_child(row, "BtmNativeNameCell_" + std::string(item));
        entry.name = entry.name_cell ? named_child(entry.name_cell, "BtmNativeName" + std::to_string(state.rows.size())) : nullptr;
        entry.item = good->item;
        entry.item_id = item_id;
        entry.sides = good->sides;
        entry.profit = named_child(row, "BtmNativeProfit_" + std::string(item));
        if (!entry.profit || !entry.name) {
            return false;
        }
        entry.normalized_name = normalize_trade_search(label->name);
        entry.visible = state.rows.size() < 7;
        entry.light = state.rows.size() % 2 != 0;
        for (std::size_t index = 0; index < entry.sources.size(); ++index) {
            auto& source = entry.sources[index];
            source.amount = named_child(row, "BtmNativeStockAmount" + std::to_string(index) + "_" + std::string(item));
            if (!source.amount) {
                return false;
            }
        }
        for (const auto control : children(row)) {
            FilterControl filter{};
            if (!decode_filter(widget_name(control), filter)) {
                continue;
            }
            const auto indicator = named_child(control, std::string(widget_name(control)) + "_Indicator");
            const auto disabled = named_child(control, std::string(widget_name(control)) + "_Disabled");
            if (!indicator || !disabled || filter.item_id != item_id) {
                return false;
            }
            entry.controls.push_back({control, indicator, disabled, good->item, filter.side, false, good->sides[filter.side]});
        }
        if (entry.controls.size() != good->sides.size()) {
            return false;
        }
        state.rows.push_back(std::move(entry));
    }
    return state.rows.size() == view->goods->size();
}

bool apply_geometry(const std::byte* image, Panel& state, std::size_t axis, int index) {
    auto& old_index = state.applied[axis];
    if (old_index == index) {
        return true;
    }
    const auto widget = axis == 4 ? state.thumb : state.panel;
    if (old_index >= 0 && !set_style_class(image, widget, state.classes[axis][old_index], false)) {
        return false;
    }
    if (index >= 0 && !set_style_class(image, widget, state.classes[axis][index], true)) {
        return false;
    }
    old_index = index;
    return true;
}

bool valid_rect(const NativeRect& rect) {
    return std::ranges::all_of(rect, [](float value) { return std::isfinite(value); }) &&
        rect[2] > 0 && rect[3] > 0;
}

void* find_search_editor(const std::byte* image, const void* search) {
    const auto editor_vtable = game_address(GameAddress::editor_vtable);
    const auto extra = field<const void*>(search, 0xa0);
    const auto child = extra ? field<const void*>(extra, 0x70) : nullptr;
    const auto editor = child ? field<void*>(child, 0xe0) : nullptr;
    if (!editor || field<const void*>(child, 0x38) != search ||
        field<const std::byte*>(editor, 0) != image + editor_vtable || field<const void*>(editor, 8) != child) {
        return nullptr;
    }
    return editor;
}

class NativeString {
public:
    NativeString(const std::byte* image, const std::string& text) :
        image_(image), value(image + game_address(GameAddress::empty_string)) {
        reinterpret_cast<void (*)(const void**, const char*)>(image_ + game_address(GameAddress::make_string))(&value, text.c_str());
    }
    ~NativeString() { reinterpret_cast<void (*)(const void**)>(image_ + game_address(GameAddress::destroy_string))(&value); }
    NativeString(const NativeString&) = delete;
    NativeString& operator=(const NativeString&) = delete;

private:
    const std::byte* image_;

public:
    const void* value;
};

bool write_search_text(const std::byte* image, const void* search, const std::string& text) {
    const auto editor = find_search_editor(image, search);
    if (!editor) {
        return false;
    }
    NativeString payload(image, text);
    struct {
        std::array<std::byte, 0x10> prefix{};
        bool handled = false;
        const void* value;
    } event{{}, false, payload.value};
    static_assert(offsetof(decltype(event), value) == 0x18);
    reinterpret_cast<void (*)(void*, void*)>(image + game_address(GameAddress::editor_event))(editor, &event);
    return event.handled;
}

bool insert_search_separator(const std::byte* image, const void* search, unsigned count) {
    const auto editor = find_search_editor(image, search);
    if (!editor || !field<std::uint8_t>(editor, 0xfc)) {
        return false;
    }
    const auto owner = field<const void*>(editor, 0x38);
    const auto wide = field<const wchar_t*>(field<const void*>(owner, 0x18), 0);
    const auto flags = field<const void*>(owner, 0x20);
    const bool placeholder = field<std::uint8_t>(flags, 0xf9) != 0;
    if (!wide && !placeholder) {
        return false;
    }
    std::wstring text = placeholder ? L"" : wide;
    const auto selection = std::minmax({field<unsigned>(editor, 0xd8), field<unsigned>(editor, 0xdc)});
    if (selection.second > text.size()) {
        return false;
    }
    const auto remaining = text.size() - (selection.second - selection.first);
    const auto limit = field<unsigned>(editor, 0xec);
    if (remaining >= limit) {
        return true;
    }
    count = static_cast<unsigned>(std::min<std::size_t>(count, limit - remaining));
    text.replace(selection.first, selection.second - selection.first, count, L';');
    const int chars = static_cast<int>(text.size());
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), chars, nullptr, 0, nullptr, nullptr);
    if (!bytes) {
        return false;
    }
    std::string utf8(bytes, '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), chars, utf8.data(), bytes,
                            nullptr, nullptr) != bytes || !write_search_text(image, search, utf8)) {
        return false;
    }
    const unsigned caret = selection.first + count;
    std::memcpy(static_cast<std::byte*>(editor) + 0xd8, &caret, sizeof(caret));
    std::memcpy(static_cast<std::byte*>(editor) + 0xdc, &caret, sizeof(caret));
    reinterpret_cast<void (*)(void*, unsigned, unsigned)>(image + game_address(GameAddress::editor_selection))(editor, caret, caret);
    reinterpret_cast<void (*)(void*)>(image + game_address(GameAddress::editor_refresh))(editor);
    return true;
}

bool write_widget_text(const std::byte* image, const void* widget, const std::string& text) {
    if (!widget_style(widget)) {
        return false;
    }
    reinterpret_cast<void (*)(const void*, const char*, bool, std::uint8_t)>(
        image + game_address(GameAddress::widget_text))(widget, text.c_str(), false, 0);
    return true;
}

bool set_locale(const std::byte* image, const Panel& state, const void* widget, unsigned from, unsigned to) {
    return from == to ||
        ((from == trade_language_count || set_style_class(image, widget, state.locale_classes[from], false)) &&
         set_style_class(image, widget, state.locale_classes[to], true));
}

bool update_locale(const std::byte* image, Panel& state) {
    const auto desired = settings.preview().language;
    if (state.locale_initialized && desired == state.locale) {
        return true;
    }
    for (const auto& [widget, key] : state.localized_widgets) {
        if (!set_locale(image, state, widget, state.locale, desired) ||
            (!key.empty() && !write_widget_text(image, widget, trade_locale_text(key, desired)))) {
            return false;
        }
    }
    if (!write_widget_text(image, state.settings_language_value, trade_locale_text("English", desired))) {
        return false;
    }
    for (auto& row : state.rows) {
        const auto localized = trade_localized_item(row.item_id, desired);
        if (!localized || !write_widget_text(image, row.name, localized->name)) {
            return false;
        }
        row.normalized_name = normalize_trade_search(localized->name);
    }
    if (state.locale != desired) {
        state.first_row = 0;
    }
    state.locale = desired;
    state.locale_initialized = true;
    return true;
}

bool update_fonts(const std::byte* image, Panel& state) {
    const auto& fonts = settings.preview().fonts;
    for (std::size_t group = 0; group < state.font_widgets.size(); ++group) {
        const auto desired = static_cast<unsigned>(static_cast<int>(fonts[role_font_index[group]]) + font_role_offset[group]);
        auto& applied = state.applied_fonts[group];
        if (desired == applied) {
            continue;
        }
        for (const auto widget : state.font_widgets[group]) {
            if (!set_font(image, state, widget, applied, desired)) {
                return false;
            }
        }
        if (group == 3 && !set_font(image, state, state.panel, applied, desired)) {
            return false;
        }
        applied = desired;
    }
    const auto editor = find_search_editor(image, state.search);
    if (!editor) {
        return false;
    }
    const auto widget = field<const void*>(editor, 8);
    if (widget != state.search_editor_widget) {
        if (!set_style_class(image, widget, state.font_text_class, true)) {
            return false;
        }
        state.search_editor_widget = widget;
        state.applied_editor_font = 0;
        state.applied_editor_locale = trade_language_count;
        for (unsigned index = 0; index < state.locale_classes.size(); ++index) {
            if (has_style_class(widget, state.locale_classes[index])) {
                state.applied_editor_locale = index;
                break;
            }
        }
        for (unsigned size = first_font_style; size <= last_font_style; ++size) {
            if (has_style_class(widget, state.font_classes[size - first_font_style])) {
                state.applied_editor_font = size;
                break;
            }
        }
    }
    if (!set_locale(image, state, widget, state.applied_editor_locale, state.locale)) {
        return false;
    }
    state.applied_editor_locale = state.locale;
    const auto desired = fonts[role_font_index[search_role]];
    if (state.applied_editor_font != desired) {
        if (!set_font(image, state, widget, state.applied_editor_font, desired)) {
            return false;
        }
        state.applied_editor_font = desired;
    }
    return true;
}

bool update_tooltip(const std::byte* image, Panel& state, const TooltipRequest& request) {
    const bool visible = GetTickCount64() < request.expires;
    if (visible) {
        for (std::size_t axis = 0; axis < request.position.size(); ++axis) {
            const auto desired = request.position[axis];
            auto& applied = state.tooltip_position[axis];
            if (desired != applied) {
                if ((applied >= 0 && !set_style_class(image, state.tooltip, state.classes[axis][applied], false)) ||
                    !set_style_class(image, state.tooltip, state.classes[axis][desired], true)) {
                    return false;
                }
                applied = desired;
            }
        }
        if (request.text != state.tooltip_text) {
            if (!write_widget_text(image, state.tooltip_caption, request.text)) {
                return false;
            }
            state.tooltip_text = request.text;
        }
    }
    if (visible != state.tooltip_visible) {
        if (!set_style_class(image, state.tooltip, state.hidden, !visible)) {
            return false;
        }
        state.tooltip_visible = visible;
    }
    return true;
}

bool set_table_width(const std::byte* image, const Panel& state, const void* widget, unsigned from, unsigned to) {
    return set_style_class(image, widget, state.table_width_classes[from], false) &&
        set_style_class(image, widget, state.table_width_classes[to], true);
}

bool update_settings_window(const std::byte* image, Panel& state, NativePanelFrame& frame) {
    frame.actions.push_back({field<NativeRect>(state.gear, 0x70), NativeAction::settings_open, 0});
    for (std::size_t axis = 0; axis < settings.position.size(); ++axis) {
        const auto desired = settings.position[axis];
        auto& applied = state.applied_settings_position[axis];
        if (desired != applied) {
            if ((applied >= 0 && !set_style_class(image, state.settings_window, state.classes[axis][applied], false)) ||
                !set_style_class(image, state.settings_window, state.classes[axis][desired], true)) {
                return false;
            }
            applied = desired;
        }
    }
    if (!set_style_class(image, state.settings_window, state.hidden, !settings.open) ||
        !set_style_class(image, state.settings_window, state.minimized_class, settings.minimized) ||
        !set_style_class(image, state.settings_body, state.hidden, settings.minimized)) {
        return false;
    }
    if (!settings.open) {
        return true;
    }
    frame.settings = field<NativeRect>(state.settings_window, 0x70);
    if (!valid_rect(frame.settings)) {
        frame.settings = {};
        return true;
    }
    frame.settings_header = field<NativeRect>(state.settings_header, 0x70);
    frame.settings_actions.push_back({field<NativeRect>(state.settings_minimize, 0x70), NativeAction::settings_minimize, 0});
    frame.settings_actions.push_back({field<NativeRect>(state.settings_cancel, 0x70), NativeAction::settings_cancel, 0});
    if (settings.minimized) {
        return true;
    }
    for (std::size_t index = 0; index < state.font_values.size(); ++index) {
        if (!set_style_class(image, state.medal_marks[index], state.hidden, index != settings.draft.medals) ||
            !set_style_class(image, state.tab_marks[index], state.hidden, !settings.draft.shows(static_cast<unsigned>(index)))) {
            return false;
        }
        const auto desired = settings.draft.fonts[index];
        if (state.settings_displayed_fonts[index] != desired) {
            if (!write_widget_text(image, state.font_values[index], std::to_string(desired))) {
                return false;
            }
            state.settings_displayed_fonts[index] = desired;
        }
    }
    const auto caption = trade_hotkey_capture_active() ? trade_locale_text("Press a key", state.locale) :
        trade_hotkey_name(settings.draft.hotkey);
    if (state.hotkey_caption != caption) {
        if (!write_widget_text(image, state.settings_hotkey, caption)) {
            return false;
        }
        state.hotkey_caption = caption;
    }
    if (!set_style_class(image, state.settings_error, state.hidden, !settings.save_error) ||
        !set_style_class(image, state.reveal_mark, state.hidden, !settings.draft.reveal_posts) ||
        !set_style_class(image, state.availability_mark, state.hidden, !settings.draft.restrict_unavailable)) {
        return false;
    }
    for (const auto& [widget, action, value] : state.settings_controls) {
        frame.settings_actions.push_back({field<NativeRect>(widget, 0x70), action, value});
    }
    return true;
}

bool minimize_settings(const std::byte* image, const Panel& state, bool minimized) {
    settings.minimized = minimized;
    return set_style_class(image, state.settings_expand_stroke, state.hidden, !minimized);
}

std::optional<std::array<int, 2>> place_price_card(NativeRect size, float x, float y,
                                                    std::span<const NativeRect> occupied, bool lock_to_post) {
    const auto [width, height, card_width, card_height] = size;
    if (card_width > width || card_height > height) {
        return std::nullopt;
    }
    const auto fits = [&](const NativeRect& r) {
        return std::ranges::none_of(occupied, [&](const NativeRect& other) {
            constexpr float gap = 4;
            return r[0] < other[0] + other[2] + gap && other[0] < r[0] + card_width + gap &&
                   r[1] < other[1] + other[3] + gap && other[1] < r[1] + card_height + gap;
        });
    };
    const float sx = width / 256;
    const float sy = height / 256;
    const auto snap = [](float value, float step, float limit) {
        return std::clamp(static_cast<int>(std::lround(value / step)), 0,
                          static_cast<int>(std::floor(limit / step)));
    };
    const auto bx = width - card_width;
    const auto by = height - card_height;
    const auto grids = [&](float left, float top) { return std::array{snap(left, sx, bx), snap(top, sy, by)}; };
    const auto rect = [&](std::array<int, 2> position) {
        return NativeRect{position[0] * sx, position[1] * sy, card_width, card_height};
    };
    // The native marker box includes space outside the painted trade medallion.
    const float preferred_offset = lock_to_post ? -10.0f : 8.0f;
    const float right = x + preferred_offset;
    const auto preferred = grids(right, y - card_height / 2);
    for (const auto option : {preferred, grids(x - card_width - 34, y - card_height / 2),
                              grids(right, y + 10), grids(right, y - card_height - 10)}) {
        if (fits(rect(option))) {
            return option;
        }
    }
    if (lock_to_post) {
        for (const float vertical : {-38.0f, 38.0f, -62.0f, 62.0f}) {
            for (const float horizontal : {preferred_offset, -card_width - 18.0f, 38.0f, -card_width - 40.0f}) {
                const auto option = grids(x + horizontal, y + vertical - card_height / 2);
                if (fits(rect(option))) {
                    return option;
                }
            }
        }
        return std::nullopt;
    }
    std::vector<int> columns{preferred[0], 0, snap(bx, sx, bx)};
    std::vector<int> rows{preferred[1], 0, snap(by, sy, by)};
    for (const auto& other : occupied) {
        columns.push_back(snap(other[0] - card_width - sx - 4, sx, bx));
        columns.push_back(snap(other[0] + other[2] + sx + 4, sx, bx));
        rows.push_back(snap(other[1] - card_height - sy - 4, sy, by));
        rows.push_back(snap(other[1] + other[3] + sy + 4, sy, by));
    }
    float best = std::numeric_limits<float>::infinity();
    std::optional<std::array<int, 2>> picked;
    for (const int column : columns) {
        for (const int row : rows) {
            const std::array option{column, row};
            const auto bounds = rect(option);
            const auto dx = bounds[0] - preferred[0] * sx;
            const auto dy = bounds[1] - preferred[1] * sy;
            const auto distance = dx * dx + dy * dy;
            if (distance < best && fits(bounds)) {
                best = distance;
                picked = option;
            }
        }
    }
    return picked;
}

bool update_price_labels(const std::byte* image, Panel& state, const TradeView& view, NativePanelFrame& frame) {
    const auto selection = trade_selection();
    std::unordered_set<std::uint16_t> visible_posts;
    std::unordered_set<std::uint16_t> visible_filters;
    std::vector<NativeRect> occupied;
    const float pixels_per_unit = frame.header[3] / 36.0f;
    const float width = frame.viewport[2] / pixels_per_unit;
    const float height = frame.viewport[3] / pixels_per_unit;
    for (const auto& window : {frame.panel, frame.settings}) {
        if (valid_rect(window)) {
            occupied.push_back({(window[0] - frame.viewport[0]) / pixels_per_unit,
                                (window[1] - frame.viewport[1]) / pixels_per_unit,
                                window[2] / pixels_per_unit, window[3] / pixels_per_unit});
        }
    }
    const auto& preview = settings.preview();
    const auto font = preview.fonts[0];
    const auto font_index = font - min_trade_font;
    for (const auto& marker : view.markers) {
        if (!marker.discovered && !settings.saved.reveal_posts) {
            continue;
        }
        const auto found = state.posts.find(marker.store);
        if (found == state.posts.end()) {
            return false;
        }
        auto& post = found->second;
        std::unordered_set<std::uint32_t> visible_rows;
        std::size_t name_width = 0;
        std::size_t amount_width = 0;
        std::size_t unit_width = 0;
        const auto text_width = [&](std::string_view digits, std::size_t inset) {
            const auto pixels = std::accumulate(digits.begin(), digits.end(), inset,
                [&](std::size_t total, char digit) {
                    return total + state.digit_advances[font_index][static_cast<std::size_t>(digit - '0')];
                });
            return (pixels + price_width_step - 1) / price_width_step;
        };
        bool has_medals = false;
        bool has_routes = false;
        for (const auto& price : marker.prices) {
            if (!selection[price.side].test(price.item)) {
                continue;
            }
            const auto key = static_cast<std::uint32_t>(price.item) * 2 + price.side;
            const auto target = post.rows.find(key);
            if (target == post.rows.end()) {
                return false;
            }
            visible_rows.insert(key);
            auto& row = target->second;
            const auto localized = trade_localized_item(row.item_id, state.locale);
            if (!localized || localized->widths[font_index] >= state.label_width_classes.size()) {
                return false;
            }
            name_width = std::max(name_width, localized->widths[font_index]);
            const auto& previous = row.price;
            const bool font_changed = row.font != font;
            if (font_changed) {
                for (const auto widget : {row.widget, row.name, row.amount, row.units, row.currency, row.unit_icon, row.icon, row.medal, row.route_icon}) {
                    if (!set_font(image, state, widget, row.font, font)) {
                        return false;
                    }
                }
                row.font = font;
            }
            if (font_changed || row.locale != state.locale) {
                if (!set_locale(image, state, row.name, row.locale, state.locale) ||
                    !write_widget_text(image, row.name, localized->name)) {
                    return false;
                }
                row.locale = state.locale;
            }
            if (!previous || previous->amount != price.amount || font_changed) {
                const auto amount = std::to_string(price.amount);
                if (!write_widget_text(image, row.amount, amount)) {
                    return false;
                }
                row.amount_width = text_width(amount, price_text_inset);
            }
            if (!previous || previous->units != price.units || font_changed) {
                if (price.units) {
                    const auto digits = std::to_string(*price.units);
                    if (!write_widget_text(image, row.units, digits)) {
                        return false;
                    }
                    row.unit_width = text_width(digits, price_text_inset + unit_column_spacing);
                } else {
                    row.unit_width = 0;
                }
                if (!set_style_class(image, row.units, state.hidden, !price.units) ||
                    !set_style_class(image, row.unit_icon, state.hidden, !price.units)) {
                    return false;
                }
            }
            amount_width = std::max(amount_width, row.amount_width);
            unit_width = std::max(unit_width, row.unit_width);
            const auto rank = static_cast<unsigned>(price.medal);
            const auto medal = rank <= preview.medals ? rank : 0;
            has_medals |= medal != 0;
            const auto old_medal = row.shown_medal;
            if (old_medal != medal) {
                for (const auto part : children(row.medal)) {
                    if (std::ranges::find(row.ranks, part) != row.ranks.end()) {
                        continue;
                    }
                    if ((old_medal && !set_style_class(image, part, state.medal_classes[old_medal - 1], false)) ||
                        (medal && !set_style_class(image, part, state.medal_classes[medal - 1], true))) {
                        return false;
                    }
                }
                for (const auto displayed : {old_medal, medal}) {
                    if (!displayed) {
                        continue;
                    }
                    const auto symbol = row.ranks[displayed - 1];
                    const bool hide = displayed != medal;
                    if (!set_style_class(image, symbol, state.hidden, hide)) {
                        return false;
                    }
                    for (const auto stroke : children(symbol)) {
                        if (!set_style_class(image, stroke, state.hidden, hide)) {
                            return false;
                        }
                    }
                }
                if (!set_style_class(image, row.medal, state.hidden, medal == 0)) {
                    return false;
                }
                row.shown_medal = medal;
            }
            const auto route = view.routes->find(price.item);
            const bool marked = state.shown_routes.test(price.item) && selection[1 - price.side].test(price.item) &&
                route != view.routes->end() &&
                marker.store == (price.side ? route->second.buy_store : route->second.sell_store);
            if (row.marked != marked) {
                if (!set_style_class(image, row.route_icon, state.hidden, !marked)) {
                    return false;
                }
                row.marked = marked;
            }
            has_routes |= marked;
            row.price = price;
        }
        const float x = marker.right * width;
        const float y = marker.middle * height;
        const bool compact = !has_medals;
        const auto size = static_cast<int>(name_width + amount_width + unit_width +
                                           (has_routes ? price_route_gutter_units : 0));
        const auto label_width = price_block_inset + static_cast<float>(price_width_step) *
            static_cast<float>(size) - (compact ? price_medal_gutter : 0);
        const float label_height = static_cast<float>(std::max(21u, font + 7)) *
            static_cast<float>(visible_rows.size()) + 6.0f;
        const float header_height = post_filter_height + post_filter_gap;
        auto placement = visible_rows.empty() ? std::nullopt :
            place_price_card({width, height, label_width, label_height + header_height}, x, y - header_height, occupied, false);
        const bool show_card = placement.has_value();
        if (!show_card) {
            placement = place_price_card({width, height, post_filter_width, post_filter_height}, x, y, occupied, true);
        }
        if (!placement) {
            continue;
        }
        const auto& position = *placement;
        const float left = position[0] * width / 256;
        const float top = position[1] * height / 256;
        if (position != post.applied) {
            const auto style = widget_style(post.anchor);
            const auto classes = style ? field<void*>(style, 8) : nullptr;
            if (!classes) {
                return false;
            }
            for (std::size_t axis = 0; axis < position.size(); ++axis) {
                const auto current = post.applied[axis];
                if (current == position[axis]) {
                    continue;
                }
                if ((current >= 0 && !change_style_class(image, classes, state.classes[axis][current], false)) ||
                    !change_style_class(image, classes, state.classes[axis][position[axis]], true)) {
                    return false;
                }
            }
            reinterpret_cast<void (*)(void*)>(image + order_style_classes)(classes);
            reinterpret_cast<void (*)(void*)>(image + apply_style)(style);
            post.applied = position;
        }
        visible_filters.insert(marker.store);
        if (!post.filter_visible) {
            if (!set_style_class(image, post.filter, state.hidden, false)) {
                return false;
            }
            post.filter_visible = true;
        }
        frame.post_actions.push_back({{
            frame.viewport[0] + left * pixels_per_unit, frame.viewport[1] + top * pixels_per_unit,
            post_filter_width * pixels_per_unit, post_filter_height * pixels_per_unit},
            NativeAction::post_filter, marker.store});
        occupied.push_back({left, top, show_card ? label_width : post_filter_width,
                            show_card ? label_height + header_height : post_filter_height});
        if (!show_card) {
            continue;
        }
        visible_posts.insert(marker.store);
        if (compact != post.compact) {
            if (!set_style_class(image, post.widget, state.price_compact, compact)) {
                return false;
            }
            post.compact = compact;
        }
        if (static_cast<std::size_t>(size) >= state.label_width_classes.size() ||
            amount_width >= state.amount_width_classes.size() || unit_width >= state.unit_width_classes.size()) {
            return false;
        }
        if (post.applied_width != size) {
            if ((post.applied_width >= 0 &&
                 !set_style_class(image, post.widget, state.label_width_classes[post.applied_width], false)) ||
                !set_style_class(image, post.widget, state.label_width_classes[size], true)) {
                return false;
            }
            post.applied_width = size;
        }
        for (auto& [key, row] : post.rows) {
            const bool visible = visible_rows.contains(key);
            if (visible && row.route_gutter != has_routes) {
                if (!set_style_class(image, row.content, state.price_route_class, has_routes)) {
                    return false;
                }
                row.route_gutter = has_routes;
            }
            const bool route_icon_at_edge = compact || row.shown_medal != 0;
            if (visible && row.marked && row.route_icon_at_edge != route_icon_at_edge) {
                if (!set_style_class(image, row.route_icon, state.price_route_edge_class, route_icon_at_edge)) {
                    return false;
                }
                row.route_icon_at_edge = route_icon_at_edge;
            }
            if (visible && row.compact != compact) {
                for (const auto widget : {row.amount, row.units, row.currency, row.unit_icon}) {
                    if (!set_style_class(image, widget, state.price_compact, compact)) {
                        return false;
                    }
                }
                row.compact = compact;
            }
            if (visible && row.applied_amount_width != amount_width) {
                const auto previous = row.applied_amount_width;
                if ((previous && !set_style_class(image, row.amount, state.amount_width_classes[previous], false)) ||
                    !set_style_class(image, row.amount, state.amount_width_classes[amount_width], true)) {
                    return false;
                }
                row.applied_amount_width = amount_width;
            }
            if (visible && row.applied_unit_width != unit_width) {
                const auto previous = row.applied_unit_width;
                for (const auto widget : {row.amount, row.units, row.currency}) {
                    if ((previous && !set_style_class(image, widget, state.unit_width_classes[previous], false)) ||
                        (unit_width && !set_style_class(image, widget, state.unit_width_classes[unit_width], true))) {
                        return false;
                    }
                }
                row.applied_unit_width = unit_width;
            }
            if (row.visible != visible) {
                if (!set_style_class(image, row.widget, state.hidden, !visible)) {
                    return false;
                }
                row.visible = visible;
            }
        }
        if (post.active_rows == 0 && !set_style_class(image, post.widget, state.hidden, false)) {
            return false;
        }
        post.active_rows = visible_rows.size();
    }

    for (auto& [store, post] : state.posts) {
        if (post.filter_visible && !visible_filters.contains(store)) {
            if (!set_style_class(image, post.filter, state.hidden, true)) {
                return false;
            }
            post.filter_visible = false;
        }
        if (post.active_rows != 0 && !visible_posts.contains(store)) {
            if (!set_style_class(image, post.widget, state.hidden, true)) {
                return false;
            }
            for (auto& [key, row] : post.rows) {
                if (row.visible) {
                    if (!set_style_class(image, row.widget, state.hidden, true)) {
                        return false;
                    }
                    row.visible = false;
                }
            }
            post.active_rows = 0;
        }
    }
    return true;
}

bool read_search_text(const std::byte* image, const void* search, std::string& query) {
    const auto editor = find_search_editor(image, search);
    if (!editor) {
        return false;
    }
    const auto owner = field<const void*>(editor, 0x38);
    const auto flags = field<const void*>(owner, 0x20);
    const auto string = field<const void*>(owner, 0);
    const auto text = field<const char*>(string, 0);
    query = field<std::uint8_t>(flags, 0xf9) || !text ? std::string{} : std::string(text);
    return true;
}

const std::vector<CargoItem>* active_cargo(Panel& state, const TradeCargo& cargo) {
    if (cargo.error) {
        return nullptr;
    }
    if (state.section == 0) {
        return cargo.horse_error ? nullptr : &cargo.horse;
    }
    if (state.section == unpacked_section) {
        return cargo.unpacked_error ? nullptr : &cargo.unpacked;
    }
    if (state.section == 2) {
        return cargo.camp_error ? nullptr : &cargo.camp;
    }
    if (state.section != 1 || cargo.wagons.empty()) {
        return nullptr;
    }

    const auto selected = std::ranges::find(cargo.wagons, state.wagon, &CargoLoad::roster_id);
    if (selected != cargo.wagons.end()) {
        return &selected->items;
    }
    const auto summoned = std::ranges::find(cargo.wagons, true, &CargoLoad::summoned);
    const auto most_loaded = std::ranges::max_element(cargo.wagons, {}, [](const CargoLoad& load) {
        return std::accumulate(load.items.begin(), load.items.end(), std::int64_t{},
                               [](auto total, const CargoItem& item) { return total + item.quantity; });
    });
    const auto first = std::ranges::count(cargo.wagons, true, &CargoLoad::summoned) == 1 ? summoned : most_loaded;
    state.wagon = first->roster_id;
    state.wagon_page = static_cast<std::size_t>(first - cargo.wagons.begin()) / state.wagon_options.size();
    return &first->items;
}

bool update_cargo(const std::byte* image, Panel& state, const TradeCargo& cargo, NativePanelFrame& frame) {
    const auto hit = [&](const void* widget, NativeAction action, std::uint32_t value = 0) {
        const auto bounds = field<NativeRect>(widget, 0x70);
        if (valid_rect(bounds)) {
            frame.actions.push_back({bounds, action, value});
        }
    };
    const auto visible = [&](const void* widget, bool display) {
        return set_style_class(image, widget, state.hidden, !display);
    };
    const auto label = [&](const void* widget, std::string text) {
        auto& previous = state.text[widget];
        if (previous == text) {
            return true;
        }
        if (!write_widget_text(image, widget, text)) {
            return false;
        }
        previous = std::move(text);
        return true;
    };
    const auto wagon_label = [&](std::size_t index) {
        const auto& name = cargo.wagons[index].name;
        if (std::ranges::count(cargo.wagons, name, &CargoLoad::name) == 1) {
            return name;
        }
        const auto number = std::count_if(cargo.wagons.begin(), cargo.wagons.begin() + index + 1,
                                          [&](const CargoLoad& load) { return load.name == name; });
        return name + " " + std::to_string(number);
    };
    hit(state.minimize, NativeAction::minimize);
    if (state.minimized) {
        return true;
    }
    for (std::uint32_t index = 0; index < state.tabs.size(); ++index) {
        const bool active = state.section == static_cast<int>(index);
        if (!set_style_class(image, state.tabs[index], state.active_class, active) ||
            !visible(state.tab_frames[index], active)) {
            return false;
        }
        hit(state.tabs[index], NativeAction::section, index);
    }
    if (state.section == -1) {
        return visible(state.wagon_menu, false);
    }

    const auto items = active_cargo(state, cargo);
    const bool wagon = state.section == 1;
    const bool has_wagons = wagon && !cargo.error && !cargo.wagons.empty();
    const bool menu = has_wagons && state.wagon_menu_open;
    const bool has_items = items && !items->empty();
    if (!visible(state.wagon_selector, has_wagons) ||
        !visible(state.wagon_menu, menu) || !visible(state.cargo_status, !menu && !has_items)) {
        return false;
    }
    const bool unavailable = cargo.error || (state.section == 0 && cargo.horse_error) ||
        (state.section == 2 && cargo.camp_error) || (state.section == unpacked_section && cargo.unpacked_error);
    if (!has_items && !menu &&
        !label(state.cargo_status, trade_locale_text(unavailable ? "Cargo unavailable" : wagon && cargo.wagons.empty() ?
               "No wagons" : "No trade goods", state.locale))) {
        return false;
    }
    if (has_wagons) {
        const auto current = std::ranges::find(cargo.wagons, state.wagon, &CargoLoad::roster_id);
        if (!label(state.wagon_name, wagon_label(static_cast<std::size_t>(current - cargo.wagons.begin())))) {
            return false;
        }
        hit(state.wagon_selector, NativeAction::wagon_menu);
    }

    const float width = frame.panel[2] / (frame.header[3] / 36.0f);
    const auto icon_slots = static_cast<std::size_t>(std::clamp((width - 68.0f) / 34.0f, 1.0f,
                                                              static_cast<float>(max_cargo_slots)));
    const auto page_size = menu ? state.wagon_options.size() : icon_slots;
    const auto count = menu ? cargo.wagons.size() : has_items ? items->size() : 0;
    auto& page = menu ? state.wagon_page : state.cargo_page;
    const auto last_page = count == 0 ? 0 : (count - 1) / page_size;
    page = std::min(page, last_page);
    const auto first = page * page_size;
    if (!visible(state.previous, !menu && page != 0) ||
        !visible(state.next, !menu && page < last_page) ||
        !visible(state.wagon_pages, menu && last_page != 0) ||
        !visible(state.wagon_previous, menu && page != 0) ||
        !visible(state.wagon_next, menu && page < last_page)) {
        return false;
    }
    if (page != 0) {
        hit(menu ? state.wagon_previous : state.previous, NativeAction::cargo_page, 0);
    }
    if (page < last_page) {
        hit(menu ? state.wagon_next : state.next, NativeAction::cargo_page, 1);
    }
    for (std::size_t index = 0; index < state.wagon_options.size(); ++index) {
        const auto entry = first + index;
        const auto widget = state.wagon_options[index];
        const bool show_option = menu && entry < count;
        if (!visible(widget, show_option)) {
            return false;
        }
        if (show_option) {
            const auto& option = cargo.wagons[entry];
            const auto name = state.wagon_option_names[index];
            const bool selected = option.roster_id == state.wagon;
            if (!label(name, wagon_label(entry)) ||
                !set_style_class(image, widget, state.filter_on_class, selected) ||
                !set_style_class(image, state.wagon_option_indicators[index], state.filter_on_class, selected)) {
                return false;
            }
            hit(widget, NativeAction::wagon_option, cargo.wagons[entry].roster_id);
        }
    }

    for (std::uint32_t i = 0; i < state.bulk.size(); ++i) {
        if (!visible(state.bulk[i], has_items)) {
            return false;
        }
        if (has_items && !menu) {
            hit(state.bulk[i], NativeAction::cargo_filter, i);
        }
    }
    for (auto& icon : state.icons) {
        int position = -1;
        if (!menu && has_items) {
            const auto start = items->begin() + first;
            const auto end = items->begin() + std::min(first + page_size, count);
            const auto found = std::ranges::find(std::ranges::subrange(start, end), icon.item, &CargoItem::item);
            if (found != end) {
                position = static_cast<int>(found - start);
                if (icon.shown_quantity != found->quantity) {
                    if (!write_widget_text(image, icon.quantity, std::to_string(found->quantity))) {
                        return false;
                    }
                    icon.shown_quantity = found->quantity;
                }
            }
        }
        if (position != icon.position) {
            if ((icon.position >= 0 && !set_style_class(image, icon.widget, state.icon_classes[icon.position], false)) ||
                (position >= 0 && !set_style_class(image, icon.widget, state.icon_classes[position], true)) ||
                !visible(icon.widget, position >= 0)) {
                return false;
            }
            icon.position = position;
        }
        if (position >= 0) {
            const bool unpacked = state.section == unpacked_section;
            if (icon.shows_unpacked != unpacked) {
                if (!visible(icon.packaged_icon, !unpacked) || !visible(icon.unpacked_icon, unpacked)) {
                    return false;
                }
                icon.shows_unpacked = unpacked;
            }
            hit(icon.widget, unpacked ? NativeAction::unpacked_icon : NativeAction::cargo_icon,
                unpacked ? icon.packed_id : icon.item);
        }
    }
    return true;
}

bool refresh_stock(Panel& state, const std::shared_ptr<const TradeCargo>& snapshot) {
    const auto wagon = state.section == 1 ? state.wagon : std::nullopt;
    if (snapshot == state.stock_snapshot && wagon == state.stock_wagon) {
        return true;
    }
    const auto& cargo = *snapshot;
    state.stock_totals.clear();
    const auto add_stock = [&](std::size_t source, const std::vector<CargoItem>& items) {
        for (const auto& item : items) {
            auto& quantity = state.stock_totals[item.item][source];
            if (item.quantity <= 0 || item.quantity > std::numeric_limits<std::int64_t>::max() - quantity) {
                OutputDebugStringW(L"Better Trade Map: TRADE_STOCK_COUNT_OUT_OF_RANGE");
                return false;
            }
            quantity += item.quantity;
        }
        return true;
    };
    if (!cargo.error) {
        if ((!cargo.horse_error && !add_stock(0, cargo.horse)) ||
            (!cargo.camp_error && !add_stock(2, cargo.camp)) ||
            (!cargo.unpacked_error && !add_stock(unpacked_section, cargo.unpacked))) {
            return false;
        }
        for (const auto& load : cargo.wagons) {
            if ((!wagon || load.roster_id == *wagon) && !add_stock(1, load.items)) {
                return false;
            }
        }
    }
    state.stock_snapshot = snapshot;
    state.stock_wagon = wagon;
    return true;
}

bool update_row_stock(const std::byte* image, const Panel& state, SearchRow& row) {
    const auto found = state.stock_totals.find(row.item);
    for (std::size_t index = 0; index < row.sources.size(); ++index) {
        auto& source = row.sources[index];
        const auto quantity = found == state.stock_totals.end() ? 0 : found->second[index];
        if (quantity == source.quantity) {
            continue;
        }
        if (!set_style_class(image, source.amount, state.hidden, quantity == 0) ||
            (quantity != 0 && !write_widget_text(image, source.amount, std::to_string(quantity)))) {
            return false;
        }
        source.quantity = quantity;
    }
    return true;
}

bool update_panel(const std::byte* image, Panel& state) {
    Requests input;
    {
        std::scoped_lock lock(panel_mutex);
        input = requests;
        requests.scroll = 0;
        requests.seek = -1;
        requests.actions.clear();
    }
    if (input.settings_position[0] >= 0) {
        settings.position = input.settings_position;
    }
    const auto view = trade_view();
    if (!view || !view->cargo || !view->discovered_offers || !view->routes) {
        return false;
    }
    const auto& cargo = *view->cargo;
    const auto available = [&](std::uint16_t item, std::uint8_t side, bool offered) {
        return offered && (!settings.saved.restrict_unavailable || settings.saved.reveal_posts ||
                           (*view->discovered_offers)[side].test(item));
    };
    const auto enabled_goods = [&] {
        auto goods = *view->goods;
        for (auto& good : goods) {
            for (std::uint8_t side = 0; side < good.sides.size(); ++side) {
                good.sides[side] = available(good.item, side, good.sides[side]);
            }
        }
        return goods;
    };
    bool select_filtered = false;
    for (const auto& [action, value] : input.actions) {
        switch (action) {
        case NativeAction::settings_open:
            if (!settings.open) {
                settings.draft = settings.saved;
                settings.save_error = false;
                settings.open = true;
            }
            if (!minimize_settings(image, state, false)) {
                return false;
            }
            break;
        case NativeAction::settings_minimize:
            set_trade_hotkey_capture(false);
            if (!minimize_settings(image, state, !settings.minimized)) {
                return false;
            }
            break;
        case NativeAction::settings_cancel:
            set_trade_hotkey_capture(false);
            settings.open = false;
            break;
        case NativeAction::settings_apply:
            set_trade_hotkey_capture(false);
            if (save_trade_settings(settings.draft)) {
                settings.saved = settings.draft;
                set_trade_hotkey(settings.saved.hotkey);
                set_reveal_trade_posts(settings.saved.reveal_posts);
                settings.open = false;
            } else {
                settings.save_error = true;
                OutputDebugStringW(L"Better Trade Map: TRADE_SETTINGS_SAVE_FAILED");
            }
            break;
        case NativeAction::language_prev:
            settings.draft.language = (settings.draft.language + trade_language_count - 1) % trade_language_count;
            break;
        case NativeAction::language_next:
            settings.draft.language = (settings.draft.language + 1) % trade_language_count;
            break;
        case NativeAction::language_reset:
            settings.draft.language = TradeSettings{}.language;
            break;
        case NativeAction::hotkey_listen:
            set_trade_hotkey_capture(!trade_hotkey_capture_active());
            break;
        case NativeAction::hotkey_received:
            if (settings.open && !settings.minimized && valid_trade_hotkey(value)) {
                settings.draft.hotkey = value;
            }
            break;
        case NativeAction::font_smaller:
            settings.draft.fonts[value] = std::max(min_trade_font, settings.draft.fonts[value] - 1);
            break;
        case NativeAction::font_larger:
            settings.draft.fonts[value] = std::min(max_trade_font, settings.draft.fonts[value] + 1);
            break;
        case NativeAction::font_reset:
            settings.draft.fonts[value] = TradeSettings{}.fonts[value];
            break;
        case NativeAction::medals_set:
            settings.draft.medals = value;
            break;
        case NativeAction::medals_reset:
            settings.draft.medals = TradeSettings{}.medals;
            break;
        case NativeAction::tabs_toggle:
            settings.draft.tabs ^= 1u << value;
            break;
        case NativeAction::tabs_reset:
            settings.draft.tabs = TradeSettings{}.tabs;
            break;
        case NativeAction::reveal_toggle:
            settings.draft.reveal_posts = !settings.draft.reveal_posts;
            break;
        case NativeAction::availability_toggle:
            settings.draft.restrict_unavailable = !settings.draft.restrict_unavailable;
            break;
        case NativeAction::select_all:
            select_filtered = true;
            break;
        case NativeAction::select_side:
            select_trade_filters(enabled_goods(), static_cast<std::uint8_t>(value));
            break;
        case NativeAction::selected_only:
            state.selected_only = !state.selected_only;
            state.first_row = 0;
            break;
        case NativeAction::hide_unavailable:
            state.hide_unavailable = !state.hide_unavailable;
            state.first_row = 0;
            break;
        case NativeAction::both_ways_only:
            state.both_ways_only = !state.both_ways_only;
            state.first_row = 0;
            break;
        case NativeAction::profit_route:
            state.shown_routes.flip(value);
            break;
        case NativeAction::stock_filter: {
            const bool active = state.stock_filters.flip(value).test(value);
            if (!set_style_class(image, state.stock_headings[value], state.stock_active_class, active) ||
                !set_style_class(image, state.stock_heading_icons[value], state.stock_active_class, active)) {
                return false;
            }
            state.first_row = 0;
            break;
        }
        case NativeAction::filter_menu_toggle:
            state.filter_menu_open = !state.filter_menu_open;
            break;
        case NativeAction::filter_menu_close:
            state.filter_menu_open = false;
            break;
        case NativeAction::minimize:
            state.minimized = !state.minimized;
            state.filter_menu_open = false;
            if ((state.minimized && !apply_geometry(image, state, 3, -1)) ||
                !set_style_class(image, state.panel, state.minimized_class, state.minimized) ||
                !set_style_class(image, state.contents, state.hidden, state.minimized) ||
                !set_style_class(image, state.minimize_stroke, state.hidden, !state.minimized)) {
                return false;
            }
            break;
        case NativeAction::section:
            state.section = state.section == static_cast<int>(value) ? -1 : static_cast<int>(value);
            state.cargo_page = 0;
            state.first_row = 0;
            state.wagon_menu_open = false;
            if (!set_style_class(image, state.cargo, state.hidden, state.section == -1) ||
                !set_style_class(image, state.cargo, state.wagon_class, state.section == 1) ||
                !set_style_class(image, state.strip, state.wagon_class, state.section == 1) ||
                !set_style_class(image, state.list, state.wagon_class, state.section == 1) ||
                !set_style_class(image, state.list, state.expanded_class, state.section >= 0 && state.section != 1)) {
                return false;
            }
            break;
        case NativeAction::cargo_filter:
            if (const auto items = active_cargo(state, cargo); items && !items->empty()) {
                std::vector<std::uint16_t> ordinals;
                std::ranges::transform(*items, std::back_inserter(ordinals), &CargoItem::item);
                replace_trade_filters(ordinals, static_cast<CargoFilter>(value), enabled_goods());
            }
            break;
        case NativeAction::post_filter: {
            const auto marker = std::ranges::find(view->markers, value, &TradeMarker::store);
            if (marker != view->markers.end() && (marker->discovered || settings.saved.reveal_posts)) {
                select_trade_post(marker->store);
                state.first_row = 0;
            }
            break;
        }
        case NativeAction::unpacked_icon: {
            const auto name = trade_localized_item(value, settings.preview().language);
            if (!name || !write_search_text(image, state.search, name->name)) {
                return false;
            }
            break;
        }
        case NativeAction::cargo_icon: {
            const auto good = std::ranges::lower_bound(*view->goods, value, {}, &TradeGood::item);
            if (good == view->goods->end() || good->item != value ||
                !trade_localized_item(good->id, settings.preview().language) ||
                !write_search_text(image, state.search, trade_localized_item(good->id, settings.preview().language)->name)) {
                return false;
            }
            break;
        }
        case NativeAction::cargo_page: {
            auto& page = state.wagon_menu_open ? state.wagon_page : state.cargo_page;
            page = value ? page + 1 : page - static_cast<std::size_t>(page != 0);
            break;
        }
        case NativeAction::wagon_menu:
            state.wagon_menu_open = !state.wagon_menu_open;
            break;
        case NativeAction::wagon_option:
            state.wagon = value;
            state.wagon_menu_open = false;
            state.cargo_page = 0;
            if (state.stock_filters.test(1)) {
                state.first_row = 0;
            }
            break;
        case NativeAction::search_separator:
            if (!insert_search_separator(image, state.search, value)) {
                OutputDebugStringW(L"Better Trade Map: TRADE_SEARCH_SEPARATOR_NOT_INSERTED");
            }
            break;
        case NativeAction::clear_search:
            if (!write_search_text(image, state.search, "")) {
                return false;
            }
            break;
        }
    }
    if (!read_search_text(image, state.search, state.search_text)) {
        return false;
    }
    const auto query = normalize_trade_search(state.search_text);
    const auto search_terms = trade_search_terms(query);
    for (std::size_t axis = 0; axis < input.geometry.size(); ++axis) {
        if (input.geometry[axis] >= 0 && !(axis == 3 && state.minimized) &&
            !apply_geometry(image, state, axis, input.geometry[axis])) {
            return false;
        }
    }

    const auto panel_width = static_cast<unsigned>(state.applied[2] < 0 ? initial_panel_width :
        panel_min_width + panel_width_step * state.applied[2]);
    const auto table_width = static_cast<unsigned>(std::clamp(
        (full_table_width - static_cast<int>(panel_width) + table_width_step - 1) / table_width_step, 0, compact_table_steps));

    auto frame = std::make_shared<NativePanelFrame>();
    frame->viewport = field<NativeRect>(state.viewport, 0x70);
    frame->panel = field<NativeRect>(state.panel, 0x70);
    frame->header = field<NativeRect>(state.header, 0x70);
    if (!valid_rect(frame->viewport) || !valid_rect(frame->panel) || !valid_rect(frame->header)) {
        publish(nullptr);
        return true;
    }
    if (!update_locale(image, state) || !update_settings_window(image, state, *frame) || !update_fonts(image, state) ||
        !update_tooltip(image, state, input.tooltip) ||
        !update_cargo(image, state, cargo, *frame) || !update_price_labels(image, state, *view, *frame)) {
        return false;
    }
    frame->locale = state.locale;
    if (state.minimized) {
        publish(std::move(frame));
        return true;
    }

    const float height = state.applied[3] < 0 ? initial_height : 280.0f + 3.0f * state.applied[3];
    const auto cargo_height = state.section == 1 ? 118.0f : state.section >= 0 ? 86.0f : 0.0f;
    const auto body_height = std::max(0.0f, height - rows_inset - cargo_height);
    const auto page_size = static_cast<std::size_t>(body_height / row_height);
    if (!refresh_stock(state, view->cargo)) {
        return false;
    }
    auto selection = trade_selection();
    const auto matches = [&](const SearchRow& row) {
        if (state.stock_filters.any()) {
            const auto found = state.stock_totals.find(row.item);
            if (found == state.stock_totals.end()) {
                return false;
            }
            for (unsigned source = 0; source < stock_source_count; ++source) {
                if (state.stock_filters.test(source) && found->second[source] <= 0) {
                    return false;
                }
            }
        }
        const bool sell = available(row.item, 0, row.sides[0]);
        const bool buy = available(row.item, 1, row.sides[1]);
        const bool search_matches = search_terms.empty() || std::ranges::any_of(search_terms, [&](std::string_view term) {
            return row.normalized_name.find(term) != std::string::npos;
        });
        return search_matches &&
            (!state.selected_only || selection[0].test(row.item) || selection[1].test(row.item)) &&
            (!state.hide_unavailable || sell || buy) &&
            (!state.both_ways_only || (sell && buy));
    };
    if (select_filtered) {
        std::vector<TradeGood> goods;
        for (const auto& row : state.rows) {
            if (!matches(row)) {
                continue;
            }
            goods.push_back({row.item, row.item_id, {
                available(row.item, 0, row.sides[0]), available(row.item, 1, row.sides[1])}});
        }
        select_trade_filters(goods, std::nullopt);
        selection = trade_selection();
    }
    const auto count = static_cast<std::size_t>(std::ranges::count_if(state.rows, matches));
    const auto max_first = count - std::min(count, page_size);
    if (!set_style_class(image, state.track, state.hidden, max_first == 0) ||
        !set_style_class(image, state.search_clear, state.hidden, state.search_text.empty()) ||
        !set_style_class(image, state.search_placeholder, state.hidden, !state.search_text.empty())) {
        return false;
    }
    if (!state.search_text.empty()) {
        frame->actions.push_back({field<NativeRect>(state.search_clear, 0x70), NativeAction::clear_search, 0});
    }
    if ((count == 0) != state.empty_visible) {
        if (!set_style_class(image, state.empty, state.hidden, count != 0)) {
            return false;
        }
        state.empty_visible = count == 0;
    }
    if (state.query != query) {
        state.query = query;
        state.first_row = 0;
    }
    if (input.seek >= 0) {
        state.first_row = static_cast<std::size_t>(std::lround(input.seek * static_cast<float>(max_first)));
    }
    state.first_row = static_cast<std::size_t>(std::clamp(static_cast<int>(state.first_row) + input.scroll, 0,
                                                        static_cast<int>(max_first)));
    const auto thumb = max_first ? static_cast<int>(state.first_row * 100 / max_first) : 0;
    if (!apply_geometry(image, state, 4, thumb)) {
        return false;
    }

    if (state.heading_table_width != table_width) {
        for (const auto widget : {state.profit_heading, state.headings[0], state.headings[1],
                                  state.stock_headings[0], state.stock_headings[1], state.stock_headings[2], state.stock_headings[3]}) {
            if (!set_table_width(image, state, widget, state.heading_table_width, table_width)) {
                return false;
            }
        }
        state.heading_table_width = table_width;
    }
    frame->profit_heading = field<NativeRect>(state.profit_heading, 0x70);
    const auto search_editor = find_search_editor(image, state.search);
    frame->search_focused = search_editor && field<std::uint8_t>(search_editor, 0xfc) != 0;
    frame->resize = field<NativeRect>(state.resize, 0x70);
    frame->search = field<NativeRect>(state.search, 0x70);
    frame->clear = field<NativeRect>(state.clear, 0x70);
    if (max_first) {
        frame->track = field<NativeRect>(state.track, 0x70);
    }
    frame->first_row = state.first_row;
    frame->max_first_row = max_first;
    frame->actions.push_back({field<NativeRect>(state.set_all, 0x70), NativeAction::select_all, 0});
    frame->filter_button = field<NativeRect>(state.filter_button, 0x70);
    frame->actions.push_back({frame->filter_button, NativeAction::filter_menu_toggle, 0});
    if (!set_style_class(image, state.filter_menu, state.hidden, !state.filter_menu_open) ||
        !set_style_class(image, state.filter_button, state.filter_on_class, state.filter_menu_open ||
                         state.selected_only || state.hide_unavailable || state.both_ways_only || state.stock_filters.any())) {
        return false;
    }
    if (state.filter_menu_open) {
        const float scale = frame->header[3] / 36.0f;
        const bool above = frame->filter_button[1] + (31.0f + 233.0f) * scale > frame->viewport[1] + frame->viewport[3];
        if (!set_style_class(image, state.filter_menu, state.filter_menu_above_class, above)) {
            return false;
        }
        frame->filter_menu = field<NativeRect>(state.filter_menu, 0x70);
        const std::array list_actions{NativeAction::selected_only, NativeAction::hide_unavailable, NativeAction::both_ways_only};
        const std::array list_states{state.selected_only, state.hide_unavailable, state.both_ways_only};
        for (unsigned index = 0; index < state.filter_options.size(); ++index) {
            const bool stock = index >= list_actions.size();
            const auto source = stock ? index - static_cast<unsigned>(list_actions.size()) : 0;
            const bool active = stock ? state.stock_filters.test(source) : list_states[index];
            const auto option = state.filter_options[index];
            if (!set_style_class(image, option, state.filter_on_class, active) ||
                !set_style_class(image, state.filter_indicators[index], state.filter_on_class, active)) {
                return false;
            }
            frame->filter_actions.push_back({field<NativeRect>(option, 0x70),
                                             stock ? NativeAction::stock_filter : list_actions[index], source});
        }
    }
    for (std::uint32_t side = 0; side < state.headings.size(); ++side) {
        frame->actions.push_back({field<NativeRect>(state.headings[side], 0x70), NativeAction::select_side, side});
    }
    for (std::uint32_t source = 0; source < state.stock_headings.size(); ++source) {
        frame->actions.push_back({field<NativeRect>(state.stock_headings[source], 0x70), NativeAction::stock_filter, source});
    }
    std::size_t index = 0;
    for (auto& row : state.rows) {
        const bool show = matches(row) && index++ >= state.first_row && index <= state.first_row + page_size;
        if (show != row.visible) {
            if (!set_style_class(image, row.widget, state.hidden, !show)) {
                return false;
            }
            row.visible = show;
        }
        if (!show) {
            continue;
        }
        const bool light = (index - state.first_row - 1) % 2 != 0;
        if (row.light != light) {
            if (!set_style_class(image, row.widget, state.row_light_class, light)) {
                return false;
            }
            row.light = light;
        }
        if (!update_row_stock(image, state, row)) {
            return false;
        }
        if (row.table_width != table_width) {
            for (const auto widget : {row.name_cell, row.profit, row.sources[0].amount, row.sources[1].amount, row.sources[2].amount, row.sources[3].amount}) {
                if (!set_table_width(image, state, widget, row.table_width, table_width)) {
                    return false;
                }
            }
            for (const auto& control : row.controls) {
                if (!set_table_width(image, state, control.widget, row.table_width, table_width)) {
                    return false;
                }
            }
            row.table_width = table_width;
        }
        const auto route = view->routes->find(row.item);
        std::optional<std::int64_t> profit;
        if (route != view->routes->end() && selection[0].test(row.item) && selection[1].test(row.item)) {
            profit = route->second.profit;
        }
        if (profit != row.shown_profit) {
            if (!set_style_class(image, row.profit, state.hidden, !profit) ||
                (profit && !write_widget_text(image, row.profit, std::to_string(*profit)))) {
                return false;
            }
            row.shown_profit = profit;
        }
        const auto first_stock = std::ranges::find_if(row.sources, [](const SearchRow::StockSource& source) {
            return source.quantity > 0;
        });
        const auto name_stop = profit ? 0u : static_cast<std::size_t>(first_stock - row.sources.begin()) + 1;
        if (row.name_stop != name_stop) {
            if ((row.name_stop < state.name_stop_classes.size() &&
                 !set_style_class(image, row.name_cell, state.name_stop_classes[row.name_stop], false)) ||
                (name_stop < state.name_stop_classes.size() &&
                 !set_style_class(image, row.name_cell, state.name_stop_classes[name_stop], true))) {
                return false;
            }
            row.name_stop = name_stop;
        }
        const bool active = profit && state.shown_routes.test(row.item);
        if (row.profit_active != active) {
            if (!set_style_class(image, row.profit, state.profit_active_class, active)) {
                return false;
            }
            row.profit_active = active;
        }
        if (profit) {
            const auto bounds = field<NativeRect>(row.profit, 0x70);
            if (valid_rect(bounds)) {
                frame->actions.push_back({bounds, NativeAction::profit_route, row.item});
            }
        }
        for (auto& control : row.controls) {
            const bool enabled = available(control.item, control.side, row.sides[control.side]);
            if (enabled != control.enabled) {
                if (!set_style_class(image, control.disabled, state.hidden, enabled)) {
                    return false;
                }
                control.enabled = enabled;
            }
            const bool checked = enabled && selection[control.side].test(control.item);
            if (checked != control.checked) {
                if (!set_style_class(image, control.indicator, state.hidden, !checked)) {
                    return false;
                }
                control.checked = checked;
            }
            const auto bounds = field<NativeRect>(control.widget, 0x70);
            if (enabled && valid_rect(bounds)) {
                frame->filters.push_back({bounds, control.item, control.side});
            }
        }
    }
    if (!valid_rect(frame->viewport) || !valid_rect(frame->panel) || !valid_rect(frame->search) ||
        !valid_rect(frame->resize) || (max_first && !valid_rect(frame->track)) || !valid_rect(frame->header) ||
        !valid_rect(frame->clear)) {
        publish(nullptr);
    } else {
        publish(std::move(frame));
    }
    return true;
}

}  // namespace

std::shared_ptr<const NativePanelFrame> native_panel_frame() {
    std::scoped_lock lock(panel_mutex);
    return published_frame;
}

void show_native_tooltip(std::string text, float left_fraction, float top_fraction) {
    const auto expires = text.empty() ? 0 : GetTickCount64() + 250;
    std::scoped_lock lock(panel_mutex);
    requests.tooltip = {std::move(text), {
        static_cast<int>(std::floor(std::clamp(left_fraction, 0.0f, 1.0f) * 256.0f)),
        static_cast<int>(std::floor(std::clamp(top_fraction, 0.0f, 1.0f) * 256.0f))}, expires};
}

void move_native_panel(float left_fraction, float top_fraction) {
    std::scoped_lock lock(panel_mutex);
    requests.geometry[0] = static_cast<int>(std::lround(std::clamp(left_fraction, 0.0f, 1.0f) * 256.0f));
    requests.geometry[1] = static_cast<int>(std::lround(std::clamp(top_fraction, 0.0f, 1.0f) * 256.0f));
}

void move_native_settings(float left_fraction, float top_fraction) {
    std::scoped_lock lock(panel_mutex);
    requests.settings_position = {
        static_cast<int>(std::floor(std::clamp(left_fraction, 0.0f, 1.0f) * 256.0f)),
        static_cast<int>(std::floor(std::clamp(top_fraction, 0.0f, 1.0f) * 256.0f))
    };
}

void resize_native_panel(float css_width, float css_height) {
    std::scoped_lock lock(panel_mutex);
    const auto width = std::clamp(css_width, static_cast<float>(panel_min_width), static_cast<float>(panel_max_width));
    requests.geometry[2] = static_cast<int>(std::lround((width - panel_min_width) / panel_width_step));
    constexpr float minimum_height = 316.0f;
    requests.geometry[3] = static_cast<int>(std::lround((std::clamp(css_height, minimum_height, 820.0f) - 280.0f) / 3));
}

void scroll_native_panel(int rows) {
    std::scoped_lock lock(panel_mutex);
    requests.scroll += rows;
}

void seek_native_panel(float fraction) {
    std::scoped_lock lock(panel_mutex);
    requests.seek = std::clamp(fraction, 0.0f, 1.0f);
}

void invoke_native_panel_action(NativeAction action, std::uint32_t value) {
    std::scoped_lock lock(panel_mutex);
    requests.actions.emplace_back(action, value);
}

void bind_native_trade_input(const std::byte* image, const void* map) {
    static const void* bound_map = nullptr;
    static Panel state;
    static bool loaded = false;
    static const void* visibility_panel = nullptr;
    static std::uint32_t visibility_class = 0;
    static bool previous_visibility = true;
    static const bool settings_loaded = [] {
        if (!load_trade_settings(settings.saved)) {
            return false;
        }
        set_reveal_trade_posts(settings.saved.reveal_posts);
        return true;
    }();
    if (!settings_loaded) {
        static const bool reported = [] {
            report_trade_ui(L"TRADE_SETTINGS_LOAD_FAILED");
            return true;
        }();
        static_cast<void>(reported);
        publish(nullptr);
        return;
    }
    const auto root = field<const void*>(map, 8);
    if (!root || field<const std::byte*>(root, 0) != image + widget_vtable) {
        publish(nullptr);
        return;
    }
    const auto page = named_child(root, "WorldMapPageWrap");
    const auto panel = page ? named_child(page, panel_id) : nullptr;
    const auto labels = page ? named_child(page, "BtmNativeLabels") : nullptr;
    const auto window = page ? named_child(page, "BtmNativeSettings") : nullptr;
    const auto tooltip = page ? named_child(page, "BtmNativeTooltip") : nullptr;
    if (!panel || !labels || !window || !tooltip) {
        publish(nullptr);
        bound_map = nullptr;
        return;
    }
    if (panel != visibility_panel) {
        const auto keys = named_child(panel, "BtmNativeKeys");
        if (!keys || !read_class(named_child(keys, "BtmNativeHidden"), visibility_class)) {
            if (map != bound_map) {
                report_trade_ui(L"TRADE_NATIVE_VISIBILITY_CLASS_INVALID");
                bound_map = map;
            }
            publish(nullptr);
            return;
        }
        visibility_panel = panel;
        previous_visibility = true;
    }
    const auto tab = field<unsigned>(map, map_tab_offset);
    const auto visible = trade_overlay_enabled() && settings.saved.shows(tab);
    if (visible != previous_visibility) {
        if (!set_style_class(image, panel, visibility_class, !visible) ||
            !set_style_class(image, labels, visibility_class, !visible) ||
            !set_style_class(image, window, visibility_class, !(visible && settings.open)) ||
            !set_style_class(image, tooltip, visibility_class, true)) {
            publish(nullptr);
            return;
        }
        state.tooltip_visible = false;
        previous_visibility = visible;
    }
    if (!visible) {
        publish(nullptr);
        return;
    }
    if (map != bound_map || panel != state.panel) {
        const auto view = trade_view();
        if (!view || !view->goods || !trade_names_ready()) {
            publish(nullptr);
            return;
        }
        bound_map = map;
        const auto section = state.section;
        const auto saved_wagon = state.wagon;
        const auto selected_only = state.selected_only;
        const auto hide_unavailable = state.hide_unavailable;
        const auto both_ways_only = state.both_ways_only;
        const auto shown_routes = state.shown_routes;
        const auto minimized = state.minimized;
        const auto first_row = state.first_row;
        const auto cargo_page = state.cargo_page;
        auto search_text = std::move(state.search_text);
        const auto stock_filters = state.stock_filters;
        state = {};
        loaded = load_panel(image, page, panel, state);
        if (loaded) {
            state.section = section;
            state.wagon = saved_wagon;
            state.selected_only = selected_only;
            state.hide_unavailable = hide_unavailable;
            state.both_ways_only = both_ways_only;
            state.shown_routes = shown_routes;
            state.first_row = first_row;
            state.cargo_page = cargo_page;
            state.query = normalize_trade_search(search_text);
            state.stock_filters = stock_filters;
            for (unsigned source = 0; loaded && source < stock_source_count; ++source) {
                if (stock_filters.test(source)) {
                    loaded = set_style_class(image, state.stock_headings[source], state.stock_active_class, true) &&
                        set_style_class(image, state.stock_heading_icons[source], state.stock_active_class, true);
                }
            }
            if (settings.open && settings.minimized) {
                loaded = minimize_settings(image, state, true);
            }
            if (minimized) {
                invoke_native_panel_action(NativeAction::minimize, 0);
            }
            if (section != -1) {
                loaded = set_style_class(image, state.cargo, state.hidden, false) &&
                    set_style_class(image, state.cargo, state.wagon_class, section == 1) &&
                    set_style_class(image, state.strip, state.wagon_class, section == 1) &&
                    set_style_class(image, state.list, state.wagon_class, section == 1) &&
                    set_style_class(image, state.list, state.expanded_class, section != 1);
            }
            if (loaded && !search_text.empty()) {
                loaded = write_search_text(image, state.search, search_text);
            }
            state.search_text = std::move(search_text);
        }
        if (!loaded) {
            report_trade_ui(L"TRADE_NATIVE_PANEL_LAYOUT_INVALID");
        }
    }
    if (loaded && !update_panel(image, state)) {
        loaded = false;
        report_trade_ui(L"TRADE_NATIVE_PANEL_UPDATE_FAILED");
    }
    if (!loaded) {
        publish(nullptr);
    }
}

}  // namespace trade_map
