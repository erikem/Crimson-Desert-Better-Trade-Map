#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <MinHook.h>

#include "trade_view.h"
#include "trade_native_input.h"
#include "game_addresses.h"

#include <array>
#include <cstring>

namespace trade_map {

HCURSOR load_native_panel_cursor();

namespace {

constexpr std::array<unsigned char, 15> update_prologue{
    0x48, 0x8b, 0xc4, 0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x68, 0x10, 0x48, 0x89, 0x70, 0x20,
};
const auto& world_map_vtable = game_address_ref(GameAddress::world_map_vtable);
const auto& map_update = game_address_ref(GameAddress::map_update);
using Update = void (*)(void*, float);
Update original_update = nullptr;
const auto& map_pointer_event = game_address_ref(GameAddress::map_pointer_event);
constexpr std::array<unsigned char, 14> pointer_event_prologue{
    0x48, 0x85, 0xd2, 0x0f, 0x84, 0xf9, 0x02, 0x00, 0x00, 0x48, 0x89, 0x5c, 0x24, 0x08
};
using PointerEvent = void (*)(void*, const void*);
PointerEvent original_pointer_event = nullptr;
const auto& game_set_cursor_import = game_address_ref(GameAddress::set_cursor_import);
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

bool locate_game(const std::byte* loaded) {
    wchar_t executable[32768];
    const auto length = GetModuleFileNameW(nullptr, executable, static_cast<DWORD>(std::size(executable)));
    wchar_t app_data[32768];
    const auto app_length = GetEnvironmentVariableW(L"LOCALAPPDATA", app_data, static_cast<DWORD>(std::size(app_data)));
    if (!length || length >= std::size(executable) || !app_length || app_length >= std::size(app_data)) {
        return false;
    }
    const auto cache = std::filesystem::path(app_data) / L"BetterTradeMap" / L"addresses";
    return resolve_game_addresses(executable, cache, loaded);
}

DWORD WINAPI start(void*) {
    HMODULE pinned = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&start), &pinned)) {
        return 1;
    }
    image = reinterpret_cast<const std::byte*>(GetModuleHandleW(nullptr));
    if (!image || !locate_game(image)) {
        report_trade_ui(L"TRADE_GAME_COMPATIBILITY_UNVERIFIED");
        return 1;
    }
    const auto target = const_cast<std::byte*>(image + map_update);
    void* trampoline = nullptr;
    const bool verified = field<const void*>(image, world_map_vtable + 0x120) == target &&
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
