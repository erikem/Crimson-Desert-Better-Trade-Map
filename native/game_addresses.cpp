#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>

#include "game_addresses.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <fstream>
#include <functional>
#include <limits>
#include <span>
#include <string>
#include <string_view>

namespace trade_map {
namespace {

struct Signature {
    GameAddress address;
    int displacement;
    int end;
    std::string_view pattern;
};

constexpr Signature signatures[] = {
#include "game_address_signatures.inc"
};

constexpr std::string_view cache_version = "BTM_GAME_ADDRESSES_1";
using Matches = std::array<std::uint32_t, std::size(signatures)>;
using Addresses = std::array<std::uint32_t, static_cast<std::size_t>(GameAddress::count)>;
Addresses addresses{};

constexpr std::string_view names[] = {
#define BTM_ADDRESS(name) #name,
#include "game_address_names.inc"
#undef BTM_ADDRESS
};

void report(std::wstring_view message) {
    OutputDebugStringW((L"Better Trade Map: " + std::wstring(message) + L"\n").c_str());
}

bool failed(GameAddress id) {
    const auto name = names[static_cast<std::size_t>(id)];
    report(L"TRADE_GAME_ADDRESS_UNVERIFIED " + std::wstring(name.begin(), name.end()));
    return false;
}

struct MappedFile {
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE mapping = nullptr;
    const unsigned char* bytes = nullptr;
    std::size_t size = 0;

    bool open(const std::filesystem::path& path) {
        file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        LARGE_INTEGER length{};
        if (file == INVALID_HANDLE_VALUE || !GetFileSizeEx(file, &length) ||
            length.QuadPart < sizeof(IMAGE_DOS_HEADER) || length.QuadPart > MAXDWORD) {
            return false;
        }
        size = static_cast<std::size_t>(length.QuadPart);
        mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!mapping) {
            return false;
        }
        bytes = static_cast<const unsigned char*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
        return bytes != nullptr;
    }

    ~MappedFile() {
        if (bytes) UnmapViewOfFile(bytes);
        if (mapping) CloseHandle(mapping);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
};

template <class T>
T read(const void* bytes) {
    T value;
    std::memcpy(&value, bytes, sizeof(value));
    return value;
}

struct Image {
    MappedFile file;
    IMAGE_OPTIONAL_HEADER64 header{};
    std::span<const IMAGE_SECTION_HEADER> sections;
    const IMAGE_SECTION_HEADER* code = nullptr;

    std::span<const unsigned char> contents(const IMAGE_SECTION_HEADER& section) const {
        return {file.bytes + section.PointerToRawData, section.SizeOfRawData};
    }

    const IMAGE_SECTION_HEADER* section_at(std::uint32_t rva, std::size_t length) const {
        for (const auto& s : sections) {
            if (rva >= s.VirtualAddress && std::uint64_t(rva - s.VirtualAddress) + length <= s.Misc.VirtualSize) {
                return &s;
            }
        }
        return nullptr;
    }

    bool open(const std::filesystem::path& path) {
        if (!file.open(path)) return false;
        const auto dos = read<IMAGE_DOS_HEADER>(file.bytes);
        if (dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew < 0 ||
            std::uint64_t(dos.e_lfanew) + sizeof(IMAGE_NT_HEADERS64) > file.size) return false;
        const auto nt = read<IMAGE_NT_HEADERS64>(file.bytes + dos.e_lfanew);
        if (nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
            nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC ||
            nt.FileHeader.SizeOfOptionalHeader != sizeof(header)) return false;
        header = nt.OptionalHeader;
        const auto start = static_cast<std::size_t>(dos.e_lfanew) + sizeof(nt);
        const auto count = nt.FileHeader.NumberOfSections;
        if (start + count * sizeof(IMAGE_SECTION_HEADER) > file.size) return false;
        sections = {reinterpret_cast<const IMAGE_SECTION_HEADER*>(file.bytes + start), count};
        for (const auto& s : sections) {
            if (std::uint64_t(s.PointerToRawData) + s.SizeOfRawData > file.size ||
                std::uint64_t(s.VirtualAddress) + s.Misc.VirtualSize > header.SizeOfImage) return false;
        }
        code = section_at(header.BaseOfCode, 1);
        return code && (code->Characteristics & IMAGE_SCN_MEM_EXECUTE);
    }
};

inline std::string sha256(const MappedFile& file) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return {};
    std::array<unsigned char, 32> digest{};
    const auto status = BCryptHash(algorithm, nullptr, 0, const_cast<unsigned char*>(file.bytes),
                                   static_cast<ULONG>(file.size), digest.data(), static_cast<ULONG>(digest.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) return {};
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    for (const auto byte : digest) {
        result.push_back(hex[byte >> 4]);
        result.push_back(hex[byte & 15]);
    }
    return result;
}

struct Pattern {
    std::array<unsigned char, 256> bytes{};
    std::array<bool, 256> fixed{};
    std::size_t length = 0;
    std::size_t anchor = 0;
    std::size_t anchor_length = 0;

    explicit Pattern(std::string_view source) {
        const auto hex = [](char ch) { return static_cast<unsigned>(ch >= 'a' ? ch - 'a' + 10 : ch - '0'); };
        std::size_t run = 0;
        for (std::size_t i = 0; i < source.size(); i += 2, ++length) {
            if (source[i] == '?') {
                run = 0;
                continue;
            }
            fixed[length] = true;
            bytes[length] = static_cast<unsigned char>((hex(source[i]) << 4) | hex(source[i + 1]));
            if (++run > anchor_length) {
                anchor_length = run;
                anchor = length + 1 - run;
            }
        }
    }

    bool matches(std::span<const unsigned char> region, std::size_t offset) const {
        if (offset > region.size() || length > region.size() - offset) return false;
        for (std::size_t i = 0; i < length; ++i) {
            if (fixed[i] && region[offset + i] != bytes[i]) return false;
        }
        return true;
    }

    bool locate(std::span<const unsigned char> region, std::uint32_t& offset) const {
        const auto first = bytes.data() + anchor;
        const auto search = std::boyer_moore_horspool_searcher(first, first + anchor_length);
        const auto end = region.data() + region.size();
        bool found = false;
        for (auto cursor = region.data(); cursor < end;) {
            const auto hit = std::search(cursor, end, search);
            if (hit == end) break;
            cursor = hit + 1;
            const auto distance = static_cast<std::size_t>(hit - region.data());
            if (distance < anchor || !matches(region, distance - anchor)) continue;
            if (found) return false;
            offset = static_cast<std::uint32_t>(distance - anchor);
            found = true;
        }
        return found;
    }
};

bool read_cache(const std::filesystem::path& path, const std::string& digest, Matches& matches) {
    std::ifstream file(path, std::ios::binary);
    std::string version, fingerprint;
    if (!(file >> version >> fingerprint) || version != cache_version || fingerprint != digest) return false;
    for (auto& match : matches) {
        if (!(file >> match)) return false;
    }
    return (file >> std::ws).eof();
}

bool write_cache(const std::filesystem::path& path, const std::string& digest, const Matches& matches) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) return false;
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
    file << cache_version << '\n' << digest << '\n';
    for (const auto match : matches) file << match << '\n';
    file.close();
    if (file && MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    std::filesystem::remove(temporary, error);
    return false;
}

bool vtable_from_method(const Image& image, const IMAGE_SECTION_HEADER& section, std::uint32_t method,
                        unsigned slot, std::uint32_t& table) {
    const auto data = image.contents(section);
    const auto pointer = image.header.ImageBase + method;
    std::uint32_t result = 0;
    for (std::size_t pos = slot * 8; pos + sizeof(pointer) <= data.size(); pos += 8) {
        if (read<std::uint64_t>(data.data() + pos) != pointer) continue;
        if (result) return false;
        result = section.VirtualAddress + static_cast<std::uint32_t>(pos - slot * 8);
    }
    table = result;
    return result != 0;
}

bool validate(const Image& image, const std::byte* loaded, Matches& matches, Addresses& output, bool search) {
    const auto code = image.contents(*image.code);
    output.fill(0);
    for (std::size_t n = 0; n < std::size(signatures); ++n) {
        const auto& signature = signatures[n];
        const Pattern pattern(signature.pattern);
        auto& offset = matches[n];
        if ((search && !pattern.locate(code, offset)) || !pattern.matches(code, offset)) {
            return search ? failed(signature.address) : false;
        }
        if (std::uint64_t(offset) + pattern.length > image.code->Misc.VirtualSize) return false;
        const auto site = image.code->VirtualAddress + offset;
        if (loaded && std::memcmp(loaded + site, code.data() + offset, pattern.length) != 0) return false;
        const auto delta = signature.displacement >= 0 ?
            read<std::int32_t>(code.data() + offset + signature.displacement) : 0;
        const auto target = static_cast<std::int64_t>(site) + signature.end + delta;
        auto& value = output[static_cast<std::size_t>(signature.address)];
        if (target <= 0 || target >= image.header.SizeOfImage || (value && value != target) ||
            !image.section_at(static_cast<std::uint32_t>(target), 1)) return search ? failed(signature.address) : false;
        value = static_cast<std::uint32_t>(target);
    }
    if (std::ranges::find(output, 0u) != output.end()) return false;
    const auto map_table = output[static_cast<std::size_t>(GameAddress::world_map_vtable)];
    const auto map_update = output[static_cast<std::size_t>(GameAddress::map_update)];
    const auto section = image.section_at(map_table, 0x128);
    if (!section || (section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) return false;
    const auto data = image.contents(*section);
    const auto slot = map_table - section->VirtualAddress + 0x120;
    if (slot + 8u > data.size() || read<std::uint64_t>(data.data() + slot) != image.header.ImageBase + map_update ||
        (loaded && read<const std::byte*>(loaded + map_table + 0x120) != loaded + map_update)) return false;
    for (const auto& [id, index] : std::array{
             std::pair{GameAddress::knowledge_vtable, 32u}, std::pair{GameAddress::inventory_vtable, 33u}}) {
        auto& value = output[static_cast<std::size_t>(id)];
        const auto method = value;
        if (!vtable_from_method(image, *section, method, index, value) ||
            (loaded && read<const std::byte*>(loaded + value + index * 8) != loaded + method)) {
            return search ? failed(id) : false;
        }
    }
    return true;
}

}  // namespace

const std::uint32_t& game_address_ref(GameAddress id) {
    return addresses[static_cast<std::size_t>(id)];
}

bool resolve_game_addresses(const std::filesystem::path& executable, const std::filesystem::path& cache,
                            const std::byte* loaded_image) {
    Image image;
    if (!image.open(executable)) return false;
    const auto digest = sha256(image.file);
    if (digest.empty()) return false;
    const auto cache_file = cache / (digest + ".txt");
    Matches matches{};
    Addresses resolved{};
    if (read_cache(cache_file, digest, matches) && validate(image, loaded_image, matches, resolved, false)) {
        addresses = resolved;
        report(L"TRADE_GAME_ADDRESS_CACHE_HIT");
        return true;
    }
    report(L"TRADE_GAME_ADDRESS_SCAN");
    if (!validate(image, loaded_image, matches, resolved, true)) return false;
    if (!write_cache(cache_file, digest, matches)) {
        report(L"TRADE_GAME_ADDRESS_CACHE_WRITE_FAILED");
        return false;
    }
    addresses = resolved;
    report(L"TRADE_GAME_ADDRESS_CACHE_REBUILT");
    return true;
}

}  // namespace trade_map
