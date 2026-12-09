#include "trade_locale.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <unordered_map>
#include <vector>

namespace trade_map {
namespace {

using Translations = std::array<std::string, trade_language_count>;
using ItemLocales = std::array<LocalizedTradeItem, trade_language_count>;

std::unordered_map<std::string, Translations> labels;
std::unordered_map<std::string, std::string> bindings;
std::unordered_map<std::uint32_t, ItemLocales> items;
struct UnpackedGood {
    std::uint32_t packed_id;
    Translations names;
};
std::unordered_map<std::uint32_t, UnpackedGood> unpacked_goods;
std::unordered_map<std::uint32_t, const UnpackedGood*> unpacked_by_pack;

std::vector<std::string_view> fields(std::string_view line, char separator) {
    std::vector<std::string_view> result;
    for (auto next = line.find(separator); next != std::string_view::npos; next = line.find(separator)) {
        result.push_back(line.substr(0, next));
        line.remove_prefix(next + 1);
    }
    result.push_back(line);
    return result;
}

template <typename T>
bool parse_number(std::string_view text, T& value) {
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    return parsed.ec == std::errc{} && parsed.ptr == end;
}

}  // namespace

bool load_trade_locale(const std::filesystem::path& file) {
    std::ifstream stream(file);
    std::string line;
    if (!std::getline(stream, line) || line != "BTM_LOCALE_4") {
        return false;
    }
    while (std::getline(stream, line)) {
        const auto row = fields(line, '\t');
        if (row[0] == "T" && row.size() == trade_language_count + 1) {
            Translations translations;
            for (std::size_t index = 0; index < translations.size(); ++index) {
                if (row[index + 1].empty()) {
                    return false;
                }
                translations[index] = row[index + 1];
            }
            if (!labels.emplace(std::string(row[1]), std::move(translations)).second) {
                return false;
            }
        } else if (row[0] == "W" && row.size() == 3) {
            if (row[1].empty() || !labels.contains(std::string(row[2])) ||
                !bindings.emplace(std::string(row[1]), std::string(row[2])).second) {
                return false;
            }
        } else if (row[0] == "U" && row.size() == 3 + trade_language_count) {
            std::uint32_t id = 0;
            UnpackedGood good{};
            if (!parse_number(row[1], id) || !parse_number(row[2], good.packed_id) ||
                !items.contains(good.packed_id) || !id || id == good.packed_id) {
                return false;
            }
            for (std::size_t index = 0; index < good.names.size(); ++index) {
                if (row[index + 3].empty()) {
                    return false;
                }
                good.names[index] = row[index + 3];
            }
            const auto [entry, inserted] = unpacked_goods.emplace(id, std::move(good));
            if (!inserted || !unpacked_by_pack.emplace(entry->second.packed_id, &entry->second).second) {
                return false;
            }
        } else if (row[0] == "I" && row.size() == 2 + 2 * trade_language_count) {
            std::uint32_t id = 0;
            ItemLocales localized;
            if (!parse_number(row[1], id) || id == 0) {
                return false;
            }
            for (std::size_t index = 0; index < localized.size(); ++index) {
                auto& item = localized[index];
                item.name = row[2 + index * 2];
                const auto widths = fields(row[3 + index * 2], ',');
                if (item.name.empty() || widths.size() != trade_font_count) {
                    return false;
                }
                for (std::size_t size = 0; size < widths.size(); ++size) {
                    if (!parse_number(widths[size], item.widths[size]) || item.widths[size] == 0) {
                        return false;
                    }
                }
            }
            if (!items.emplace(id, std::move(localized)).second) {
                return false;
            }
        } else {
            return false;
        }
    }
    return stream.eof() && !labels.empty() && !bindings.empty() && !items.empty() &&
        unpacked_goods.size() == items.size();
}

std::vector<std::string_view> trade_search_terms(std::string_view query) {
    auto terms = fields(query, ';');
    constexpr std::string_view whitespace = " \t\r\n";
    for (auto& term : terms) {
        const auto start = term.find_first_not_of(whitespace);
        term = start == std::string_view::npos ? std::string_view{} :
            term.substr(start, term.find_last_not_of(whitespace) - start + 1);
    }
    std::erase_if(terms, [](std::string_view term) { return term.empty(); });
    return terms;
}

std::string_view trade_locale_binding(std::string_view widget) {
    const auto it = bindings.find(std::string(widget));
    return it == bindings.end() ? std::string_view{} : std::string_view(it->second);
}

const std::string& trade_locale_text(std::string_view key, unsigned language) {
    return labels.at(std::string(key)).at(language);
}

const LocalizedTradeItem* trade_localized_item(std::uint32_t id, unsigned language) {
    const auto it = items.find(id);
    return it == items.end() ? nullptr : &it->second.at(language);
}

std::optional<std::uint32_t> trade_packed_id(std::uint32_t raw_id) {
    const auto item = unpacked_goods.find(raw_id);
    return item == unpacked_goods.end() ? std::nullopt : std::optional{item->second.packed_id};
}

const std::string& trade_unpacked_name(std::uint32_t packed_id, unsigned language) {
    return unpacked_by_pack.at(packed_id)->names.at(language);
}

std::string normalize_trade_search(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const auto size = static_cast<int>(text.size());
    const int chars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, nullptr, 0);
    if (chars == 0) {
        return {};
    }
    std::wstring wide(chars, L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), size, wide.data(), chars) != chars) {
        return {};
    }
    const int folded_size = LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, wide.data(), chars,
                                          nullptr, 0, nullptr, nullptr, 0);
    if (folded_size == 0) {
        return {};
    }
    std::wstring folded(folded_size, L'\0');
    if (LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, wide.data(), chars,
                      folded.data(), folded_size, nullptr, nullptr, 0) != folded_size) {
        return {};
    }
    const int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, folded.data(), folded_size,
                                          nullptr, 0, nullptr, nullptr);
    if (bytes == 0) {
        return {};
    }
    std::string result(bytes, '\0');
    if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, folded.data(), folded_size,
                            result.data(), bytes, nullptr, nullptr) != bytes) {
        return {};
    }
    return result;
}

}  // namespace trade_map
