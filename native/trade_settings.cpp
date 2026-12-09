#include "trade_settings.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <string>

namespace trade_map {
namespace {

constexpr char version[] = "BTM_SETTINGS_3";

std::filesystem::path settings_path() {
    std::wstring base(32767, L'\0');
    const auto length = GetEnvironmentVariableW(L"LOCALAPPDATA", base.data(),
                                               static_cast<DWORD>(base.size()));
    if (length == 0 || length >= base.size()) {
        return {};
    }
    base.resize(length);
    return std::filesystem::path(base) / "BetterTradeMap" / "settings.txt";
}

bool valid(const TradeSettings& settings) {
    return std::ranges::all_of(settings.fonts, [](unsigned size) {
        return size >= min_trade_font && size <= max_trade_font;
    }) && settings.medals <= 3 && settings.tabs <= 15 &&
        settings.language < trade_language_count && valid_trade_hotkey(settings.hotkey);
}

}  // namespace

bool valid_trade_hotkey(unsigned key) {
    return (key >= VK_F1 && key <= VK_F24) || (key >= '0' && key <= '9') ||
        (key >= 'A' && key <= 'Z') || (key >= VK_NUMPAD0 && key <= VK_DIVIDE) ||
        (key >= VK_PRIOR && key <= VK_DOWN) || key == VK_INSERT || key == VK_DELETE ||
        key == VK_SPACE || key == VK_TAB || key == VK_BACK || key == VK_RETURN;
}

std::string trade_hotkey_name(unsigned key) {
    if (key >= VK_F1 && key <= VK_F24) {
        return "F" + std::to_string(key - VK_F1 + 1);
    }
    if ((key >= '0' && key <= '9') || (key >= 'A' && key <= 'Z')) {
        return std::string(1, static_cast<char>(key));
    }
    wchar_t name[64]{};
    const auto scan = MapVirtualKeyW(key, MAPVK_VK_TO_VSC_EX);
    const auto detail = static_cast<LONG>((scan & 0xff) << 16 | ((scan & 0xff00) ? 1u << 24 : 0));
    const int length = GetKeyNameTextW(detail, name, static_cast<int>(std::size(name)));
    char utf8[256]{};
    if (length > 0) {
        const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, name, length,
                                             utf8, static_cast<int>(sizeof(utf8)), nullptr, nullptr);
        if (bytes > 0) {
            return std::string(utf8, bytes);
        }
    }
    return std::to_string(key);
}

bool load_trade_settings(TradeSettings& settings) {
    const auto path = settings_path();
    std::error_code error;
    if (path.empty()) {
        return false;
    }
    if (!std::filesystem::exists(path, error) && !error) {
        settings = TradeSettings{};
        return true;
    }
    std::ifstream stream(path);
    std::string actual_version;
    TradeSettings loaded;
    stream >> actual_version;
    for (auto& font : loaded.fonts) {
        stream >> font;
    }
    stream >> loaded.medals >> loaded.tabs >> loaded.reveal_posts >> loaded.restrict_unavailable >> loaded.language >> loaded.hotkey;
    if (!stream || actual_version != version || !valid(loaded)) {
        return false;
    }
    stream >> std::ws;
    if (!stream.eof()) {
        return false;
    }
    settings = loaded;
    return true;
}

bool save_trade_settings(const TradeSettings& settings) {
    const auto path = settings_path();
    if (path.empty() || !valid(settings)) {
        return false;
    }
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) {
        return false;
    }
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    std::ofstream stream(temporary, std::ios::trunc);
    stream << version << '\n';
    for (auto font : settings.fonts) {
        stream << font << ' ';
    }
    stream << settings.medals << ' ' << settings.tabs << ' ' << settings.reveal_posts << ' ' << settings.restrict_unavailable << ' ' << settings.language << ' ' << settings.hotkey << '\n';
    stream.close();
    return stream && MoveFileExW(temporary.c_str(), path.c_str(),
                                 MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

}  // namespace trade_map
