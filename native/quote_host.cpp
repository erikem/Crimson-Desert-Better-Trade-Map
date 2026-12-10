#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <bcrypt.h>
#include <MinHook.h>

#include "trade_view.h"
#include "trade_native_input.h"

#include <array>
#include <cstring>

namespace trade_map {

HCURSOR load_native_panel_cursor();

namespace {

constexpr std::array<unsigned char, 32> verified_image{
    0x9a, 0x3c, 0x2e, 0xa9, 0xed, 0xeb, 0xd1, 0x15, 0xa3, 0xbb, 0xeb, 0x56, 0x91, 0xd3, 0x35, 0xd4,
    0x7c, 0x82, 0xfb, 0x86, 0x4f, 0x60, 0x4b, 0x0e, 0xd9, 0x31, 0x29, 0xcf, 0x2b, 0x3a, 0xcf, 0xe3,
};
constexpr std::array<unsigned char, 15> update_prologue{
    0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x68, 0x10, 0x48, 0x89, 0x70, 0x20,
};
constexpr std::size_t world_map_vtable = 0x5c5cd88;
constexpr std::size_t map_update = 0x1007eb0;
using Update = void (*)(void*, float);
Update original_update = nullptr;
constexpr std::size_t map_pointer_event = 0x101ce80;
constexpr std::array<unsigned char, 14> pointer_event_prologue{
    0x48, 0x85, 0xd2, 0x0f, 0x84, 0xf9, 0x02, 0x00, 0x00, 0x48, 0x89, 0x5c, 0x24, 0x08
};
using PointerEvent = void (*)(void*, const void*);
PointerEvent original_pointer_event = nullptr;
constexpr std::size_t game_set_cursor_import = 0x57f66a0;
using SetCursorFunction = HCURSOR (WINAPI*)(HCURSOR);
SetCursorFunction original_game_set_cursor = nullptr;
HCURSOR panel_game_cursor = nullptr;
const std::byte* image = nullptr;
SRWLOCK dispatch_lock = SRWLOCK_INIT;

template <typename T>
T field(const void* object, std::size_t offset) {
    T value;
    std::memcpy(&value, static_cast<const std::byte*>(object) + offset, sizeof(value));
    return value;
}

void update(void* map, float delta) {
    original_update(map, delta);
    if (TryAcquireSRWLockExclusive(&dispatch_lock)) {
        if (field<const std::byte*>(map, 0) == image + world_map_vtable) {
            update_trade_view(image, map);
            if (trade_map_visible()) {
                bind_native_trade_input(image, map);
            }
        }
        ReleaseSRWLockExclusive(&dispatch_lock);
    }
}

void update_map_pointer(void* map, const void* event) {
    if (field<const std::byte*>(map, 0) == image + world_map_vtable && native_search_pointer_active()) {
        return;
    }
    original_pointer_event(map, event);
}

bool install_map_pointer_filter() {
    const auto target = const_cast<std::byte*>(image + map_pointer_event);
    if (std::memcmp(target, pointer_event_prologue.data(), pointer_event_prologue.size()) != 0) {
        return false;
    }
    void* trampoline = nullptr;
    if (MH_CreateHook(target, reinterpret_cast<void*>(&update_map_pointer), &trampoline) != MH_OK) {
        return false;
    }
    original_pointer_event = reinterpret_cast<PointerEvent>(trampoline);
    return MH_EnableHook(target) == MH_OK;
}

HCURSOR WINAPI set_game_cursor(HCURSOR cursor) {
    const auto selected = cursor && native_panel_pointer_active() ? panel_game_cursor : cursor;
    return original_game_set_cursor(selected);
}

bool install_game_cursor_override() {
    const auto user32 = GetModuleHandleW(L"user32.dll");
    const auto expected = reinterpret_cast<SetCursorFunction>(GetProcAddress(user32, "SetCursor"));
    auto slot = reinterpret_cast<void* volatile*>(const_cast<std::byte*>(image + game_set_cursor_import));
    panel_game_cursor = load_native_panel_cursor();
    if (!expected || !panel_game_cursor || field<SetCursorFunction>(image, game_set_cursor_import) != expected) {
        return false;
    }
    DWORD original_protection = 0;
    if (!VirtualProtect(const_cast<void**>(slot), sizeof(void*), PAGE_READWRITE, &original_protection)) {
        return false;
    }
    original_game_set_cursor = expected;
    const auto previous = InterlockedCompareExchangePointer(slot, reinterpret_cast<void*>(&set_game_cursor),
                                                            reinterpret_cast<void*>(expected));
    DWORD unused = 0;
    const bool restored = VirtualProtect(const_cast<void**>(slot), sizeof(void*), original_protection, &unused) != 0;
    return restored && previous == reinterpret_cast<void*>(expected);
}

bool verify_image() {
    wchar_t path[32768];
    const auto length = GetModuleFileNameW(nullptr, path, static_cast<DWORD>(std::size(path)));
    if (!length || length == std::size(path)) {
        return false;
    }
    const auto file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                  FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return false;
    }
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    bool ok = BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0 &&
              BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) >= 0;
    std::array<unsigned char, 65536> bytes;
    while (ok) {
        DWORD size = 0;
        ok = ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &size, nullptr) != 0;
        if (!ok || size == 0) {
            break;
        }
        ok = BCryptHashData(hash, bytes.data(), size, 0) >= 0;
    }
    std::array<unsigned char, 32> digest{};
    ok = ok && BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) >= 0 &&
         digest == verified_image;
    if (hash) {
        BCryptDestroyHash(hash);
    }
    if (algorithm) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    CloseHandle(file);
    return ok;
}

DWORD WINAPI start(void*) {
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&start), &pinned)) {
        return 1;
    }
    image = reinterpret_cast<const std::byte*>(GetModuleHandleW(nullptr));
    const auto target = image ? const_cast<std::byte*>(image + map_update) : nullptr;
    void* trampoline = nullptr;
    const bool verified = image && verify_image() && field<const void*>(image, world_map_vtable + 0x120) == target &&
        std::memcmp(target, update_prologue.data(), update_prologue.size()) == 0;
    bool ready = verified && MH_Initialize() == MH_OK &&
        MH_CreateHook(target, reinterpret_cast<void*>(&update), &trampoline) == MH_OK;
    if (ready) {
        original_update = reinterpret_cast<Update>(trampoline);
        ready = MH_EnableHook(target) == MH_OK;
        if (ready && !install_map_pointer_filter()) {
            OutputDebugStringW(L"Better Trade Map: TRADE_MAP_POINTER_FILTER_UNAVAILABLE");
            return 1;
        }
        if (ready && !install_game_cursor_override()) {
            OutputDebugStringW(L"Better Trade Map: TRADE_CURSOR_OVERRIDE_UNAVAILABLE");
            return 1;
        }
        if (ready && !install_trade_renderer()) {
            OutputDebugStringW(L"Better Trade Map: TRADE_ASI_RENDERER_UNAVAILABLE");
        }
    }
    if (!ready) {
        OutputDebugStringW(L"Better Trade Map: TRADE_NATIVE_MAP_HOOK_UNAVAILABLE");
    }
    return ready ? 0 : 1;
}

}  // namespace
}  // namespace trade_map

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        const auto worker = CreateThread(nullptr, 0, trade_map::start, nullptr, 0, nullptr);
        if (!worker) {
            return FALSE;
        }
        CloseHandle(worker);
    }
    return TRUE;
}
