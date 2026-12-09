#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>
#include <MinHook.h>

#include <imgui.h>
#include <imgui_impl_dx12.h>
#include <imgui_impl_win32.h>

#include "trade_view.h"
#include "trade_native_input.h"
#include "trade_locale.h"
#include "trade_cargo.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <charconv>
#include <cfloat>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace trade_map {
namespace {

using Microsoft::WRL::ComPtr;
using Present = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT, const DXGI_PRESENT_PARAMETERS*);
using Resize = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using Resize1 = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT, DXGI_FORMAT, UINT,
                                           const UINT*, IUnknown* const*);
using Create = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory*, IUnknown*, DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**);
using CreateForWindow = HRESULT(STDMETHODCALLTYPE*)(IDXGIFactory2*, IUnknown*, HWND, const DXGI_SWAP_CHAIN_DESC1*,
                                                   const DXGI_SWAP_CHAIN_FULLSCREEN_DESC*, IDXGIOutput*, IDXGISwapChain1**);
Present present_original{};
Present1 present1_original{};
Resize resize_original{};
Resize1 resize1_original{};
Create create_original{};
CreateForWindow create_for_window_original{};
thread_local bool inside_present = false;

struct Frame {
    ComPtr<ID3D12Resource> target;
    ComPtr<ID3D12CommandAllocator> allocator;
    D3D12_CPU_DESCRIPTOR_HANDLE descriptor{};
    ImVec2 display_size{};
    UINT64 fence = 0;
};

std::recursive_mutex render_mutex;
std::mutex input_mutex;
IDXGISwapChain* active_chain = nullptr;
HWND game_window = nullptr;
WNDPROC game_proc = nullptr;
ComPtr<ID3D12CommandQueue> queue;
ComPtr<ID3D12Device> device;
ComPtr<ID3D12Fence> fence;
ComPtr<ID3D12GraphicsCommandList> commands;
ComPtr<ID3D12DescriptorHeap> srv;
ComPtr<ID3D12DescriptorHeap> rtv;
std::vector<Frame> frames;
UINT64 last_fence = 0;
std::vector<UINT> free_descriptors;
ImGuiContext* context = nullptr;
bool backend_ready = false;
bool renderer_ready = false;
bool logged_first_frame = false;
bool hotkey_down = false;
unsigned last_hotkey = default_trade_hotkey;
std::atomic<unsigned> overlay_key{default_trade_hotkey};
std::atomic<unsigned> captured_key{0};
std::atomic<bool> hotkey_capture{false};
std::atomic<bool> names_loaded{false};

struct Input {
    UINT message;
    WPARAM value;
    POINT screen;
};
std::vector<Input> input;
RECT native_panel_on_screen{};
RECT native_settings_on_screen{};
HCURSOR native_panel_cursor = nullptr;
RECT native_search_on_screen{};
RECT filter_menu_on_screen{};
RECT filter_button_on_screen{};
std::vector<RECT> post_filters_on_screen;
std::atomic<bool> native_search_hovered{false};
std::array<unsigned, 2> panel_buttons{};
std::array<unsigned, 2> game_buttons{};
bool reset_gui_input = false;

struct WheelEvent {
    DWORD time;
    WPARAM value;
    UINT message;
    bool raw;
    bool paired;
};
WheelEvent last_wheel{};

bool client_pixels(HWND window, RECT& bounds) {
    const auto previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (!previous) {
        return false;
    }
    RECT client{};
    POINT origin{};
    const bool found = GetClientRect(window, &client) && ClientToScreen(window, &origin);
    SetThreadDpiAwarenessContext(previous);
    bounds = {origin.x, origin.y, origin.x + client.right, origin.y + client.bottom};
    return found && client.right > 0 && client.bottom > 0;
}

ImVec2 screen_to_overlay(POINT position, const RECT& client, ImVec2 display) {
    return {
        static_cast<float>(position.x - client.left) * display.x / static_cast<float>(client.right - client.left),
        static_cast<float>(position.y - client.top) * display.y / static_cast<float>(client.bottom - client.top)
    };
}

void clear_input() {
    std::scoped_lock lock(input_mutex);
    reset_gui_input |= (panel_buttons[0] | panel_buttons[1]) != 0 ||
        !IsRectEmpty(&native_panel_on_screen) || !IsRectEmpty(&native_settings_on_screen);
    native_panel_on_screen = {};
    native_settings_on_screen = {};
    post_filters_on_screen.clear();
    native_search_on_screen = {};
    filter_menu_on_screen = {};
    filter_button_on_screen = {};
    native_search_hovered.store(false, std::memory_order_relaxed);
    panel_buttons = {};
    game_buttons = {};
    last_wheel = {};
    input.clear();
}

bool route_mouse(UINT message, WPARAM value, POINT pointer, bool raw = false) {
    constexpr UINT mouse_messages[][3] = {
        {WM_LBUTTONDOWN, WM_LBUTTONUP, WM_LBUTTONDBLCLK},
        {WM_RBUTTONDOWN, WM_RBUTTONUP, WM_RBUTTONDBLCLK},
        {WM_MBUTTONDOWN, WM_MBUTTONUP, WM_MBUTTONDBLCLK}
    };
    std::scoped_lock lock(input_mutex);
    const auto previous = panel_buttons[0] | panel_buttons[1];
    auto& source = panel_buttons[raw ? 1 : 0];
    auto& game_source = game_buttons[raw ? 1 : 0];
    const bool in_settings = PtInRect(&native_settings_on_screen, pointer);
    const bool in_filter_menu = !in_settings && PtInRect(&filter_menu_on_screen, pointer);
    const bool native_search = !in_settings && !in_filter_menu && PtInRect(&native_search_on_screen, pointer);
    const bool click = message == WM_LBUTTONDOWN || message == WM_RBUTTONDOWN || message == WM_MBUTTONDOWN;
    if (click && !IsRectEmpty(&filter_menu_on_screen) && !in_filter_menu &&
        (in_settings || !PtInRect(&filter_button_on_screen, pointer))) {
        invoke_native_panel_action(NativeAction::filter_menu_close, 0);
    }
    const bool over_post_filter = std::ranges::any_of(post_filters_on_screen, [&](const RECT& rect) {
        return PtInRect(&rect, pointer);
    });
    native_search_hovered.store(native_search, std::memory_order_relaxed);
    bool accept = previous != 0 || ((game_buttons[0] | game_buttons[1]) == 0 &&
        (in_settings || in_filter_menu || (!native_search && (PtInRect(&native_panel_on_screen, pointer) || over_post_filter))));
    for (unsigned button = 0; button < std::size(mouse_messages); ++button) {
        const unsigned mask = 1u << button;
        if (message == mouse_messages[button][1]) {
            accept = (source & mask) != 0;
            source &= ~mask;
            game_source &= ~mask;
        } else if (message == mouse_messages[button][0] || message == mouse_messages[button][2]) {
            if (accept) {
                source |= mask;
            } else {
                game_source |= mask;
            }
        } else {
            continue;
        }
        if (accept && ((panel_buttons[0] | panel_buttons[1]) ^ previous) & mask) {
            input.push_back({message, value, pointer});
        }
        return accept;
    }
    if (accept && (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL)) {
        const auto stamp = static_cast<DWORD>(GetMessageTime());
        if (last_wheel.message == message && last_wheel.value == value && last_wheel.raw != raw &&
            stamp - last_wheel.time <= 12 && !last_wheel.paired) {
            last_wheel.paired = true;
        } else {
            last_wheel = {stamp, value, message, raw, false};
            input.push_back({message, value, pointer});
        }
    }
    return accept;
}

bool route_raw_mouse(LPARAM handle, POINT pointer) {
    RAWINPUT packet{};
    UINT bytes = sizeof(packet);
    if (GetRawInputData(reinterpret_cast<HRAWINPUT>(handle), RID_INPUT, &packet, &bytes, sizeof(RAWINPUTHEADER)) ==
        static_cast<UINT>(-1) || packet.header.dwType != RIM_TYPEMOUSE) {
        return false;
    }
    struct MouseMessage { unsigned flag; UINT message; };
    constexpr MouseMessage messages[]{
        {RI_MOUSE_LEFT_BUTTON_DOWN, WM_LBUTTONDOWN}, {RI_MOUSE_LEFT_BUTTON_UP, WM_LBUTTONUP},
        {RI_MOUSE_RIGHT_BUTTON_DOWN, WM_RBUTTONDOWN}, {RI_MOUSE_RIGHT_BUTTON_UP, WM_RBUTTONUP},
        {RI_MOUSE_MIDDLE_BUTTON_DOWN, WM_MBUTTONDOWN}, {RI_MOUSE_MIDDLE_BUTTON_UP, WM_MBUTTONUP}
    };
    const auto& mouse = packet.data.mouse;
    if (!mouse.usButtonFlags) {
        return route_mouse(WM_MOUSEMOVE, 0, pointer, true);
    }
    bool accepted = false;
    for (const auto& [flag, message] : messages) {
        if (mouse.usButtonFlags & flag) {
            accepted |= route_mouse(message, 0, pointer, true);
        }
    }
    if (mouse.usButtonFlags & RI_MOUSE_WHEEL) {
        accepted |= route_mouse(WM_MOUSEWHEEL, MAKEWPARAM(0, mouse.usButtonData), pointer, true);
    }
    if (mouse.usButtonFlags & RI_MOUSE_HWHEEL) {
        accepted |= route_mouse(WM_MOUSEHWHEEL, MAKEWPARAM(0, mouse.usButtonData), pointer, true);
    }
    return accepted;
}

void report(const wchar_t* line) {
    OutputDebugStringW(line);
    HMODULE module = nullptr;
    wchar_t path[32768];
    if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCWSTR>(&report), &module) &&
        GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)))) {
        auto file = std::filesystem::path(path).parent_path() / L"BetterTradeMap.log";
        std::wofstream log(file, std::ios::app);
        log << GetTickCount64() << L' ' << line << L'\n';
    }
}

std::filesystem::path asset_path(const wchar_t* name) {
    HMODULE module = nullptr;
    wchar_t path[32768];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCWSTR>(&asset_path), &module) ||
        !GetModuleFileNameW(module, path, static_cast<DWORD>(std::size(path)))) {
        return {};
    }
    return std::filesystem::path(path).parent_path() / name;
}

void configure_trade_style() {
    auto& style = ImGui::GetStyle();
    style.WindowPadding = ImVec2(12, 10);
    style.FramePadding = ImVec2(7, 4);
    style.ItemSpacing = ImVec2(7, 6);
    style.CellPadding = ImVec2(7, 4);
    style.ScrollbarSize = 9;
    style.WindowRounding = 4;
    style.FrameRounding = 3;
    style.ScrollbarRounding = 4;
    style.GrabRounding = 3;
    const auto dark = ImVec4(0.14f, 0.13f, 0.11f, 0.98f);
    const auto control = ImVec4(0.21f, 0.18f, 0.14f, 1);
    const auto hover = ImVec4(0.32f, 0.26f, 0.18f, 1);
    const auto bronze = ImVec4(0.58f, 0.45f, 0.28f, 1);
    const auto gold = ImVec4(0.89f, 0.75f, 0.47f, 1);
    auto& colors = style.Colors;
    colors[ImGuiCol_Text] = ImVec4(0.96f, 0.92f, 0.84f, 1);
    colors[ImGuiCol_TextDisabled] = ImVec4(0.71f, 0.65f, 0.54f, 1);
    colors[ImGuiCol_WindowBg] = dark;
    colors[ImGuiCol_ChildBg] = dark;
    colors[ImGuiCol_Border] = bronze;
    colors[ImGuiCol_TitleBg] = dark;
    colors[ImGuiCol_TitleBgActive] = control;
    colors[ImGuiCol_TitleBgCollapsed] = dark;
    colors[ImGuiCol_FrameBg] = control;
    colors[ImGuiCol_FrameBgHovered] = hover;
    colors[ImGuiCol_FrameBgActive] = hover;
    colors[ImGuiCol_CheckMark] = gold;
    colors[ImGuiCol_Button] = control;
    colors[ImGuiCol_ButtonHovered] = hover;
    colors[ImGuiCol_ButtonActive] = bronze;
    colors[ImGuiCol_TableHeaderBg] = control;
    colors[ImGuiCol_TableRowBg] = dark;
    colors[ImGuiCol_TableRowBgAlt] = ImVec4(0.17f, 0.15f, 0.12f, 1);
    colors[ImGuiCol_ScrollbarBg] = control;
    colors[ImGuiCol_ScrollbarGrab] = bronze;
    colors[ImGuiCol_ScrollbarGrabHovered] = gold;
    colors[ImGuiCol_ScrollbarGrabActive] = gold;
    colors[ImGuiCol_ResizeGrip] = bronze;
    colors[ImGuiCol_ResizeGripHovered] = gold;
    colors[ImGuiCol_ResizeGripActive] = gold;

    wchar_t directory[MAX_PATH]{};
    if (GetWindowsDirectoryW(directory, static_cast<UINT>(std::size(directory)))) {
        const auto font = (std::filesystem::path(directory) / L"Fonts" / L"segoeui.ttf").string();
        auto stream = std::ifstream(font, std::ios::binary);
        if (stream && ImGui::GetIO().Fonts->AddFontFromFileTTF(font.c_str(), 13.5f)) {
            return;
        }
    }
    report(L"TRADE_ASI_UI_FONT_UNAVAILABLE");
}

bool game_window_matches(HWND window) {
    DWORD process = 0;
    wchar_t name[128]{};
    return window && GetWindowThreadProcessId(window, &process) && process == GetCurrentProcessId() &&
        GetClassNameW(window, name, static_cast<int>(std::size(name))) &&
        std::wstring_view(name) == L"WindowsLauncherClassName";
}

bool semicolon_key(WPARAM key) {
    const auto mapping = VkKeyScanExW(L';', GetKeyboardLayout(0));
    if (mapping == -1 || LOBYTE(mapping) != key) {
        return false;
    }
    const unsigned modifiers = ((GetKeyState(VK_SHIFT) < 0) ? 1u : 0u) |
        ((GetKeyState(VK_CONTROL) < 0) ? 2u : 0u) | ((GetKeyState(VK_MENU) < 0) ? 4u : 0u);
    return HIBYTE(mapping) == modifiers;
}

LRESULT CALLBACK input_proc(HWND hwnd, UINT message, WPARAM value, LPARAM detail) {
    const auto captured = captured_key.load(std::memory_order_acquire);
    if (captured != 0 && value == captured &&
        (message == WM_KEYDOWN || message == WM_SYSKEYDOWN || message == WM_KEYUP || message == WM_SYSKEYUP)) {
        return 0;
    }
    if ((message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && trade_map_visible() &&
        hotkey_capture.load(std::memory_order_acquire)) {
        if ((detail & (1LL << 30)) == 0 &&
            (value == VK_ESCAPE || valid_trade_hotkey(static_cast<unsigned>(value)))) {
            captured_key.store(static_cast<unsigned>(value), std::memory_order_release);
            hotkey_capture.store(false, std::memory_order_release);
            invoke_native_panel_action(NativeAction::hotkey_received,
                                       value == VK_ESCAPE ? 0u : static_cast<unsigned>(value));
        }
        return 0;
    }
    static bool separator_key_received = false;
    if (message == WM_KEYUP || message == WM_SYSKEYUP || message == WM_KILLFOCUS || message == WM_CANCELMODE) {
        separator_key_received = false;
    }
    const bool separator_key = (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && semicolon_key(value);
    const bool separator_char = (message == WM_CHAR || message == WM_SYSCHAR) && value == L';';
    if ((separator_key || separator_char) && trade_overlay_enabled() && trade_map_visible()) {
        const auto frame = native_panel_frame();
        if (frame && frame->search_focused) {
            if (separator_key || !separator_key_received) {
                invoke_native_panel_action(NativeAction::search_separator, std::max<WORD>(1, LOWORD(detail)));
            }
            separator_key_received = separator_key;
            return 0;
        }
    }
    if (message == WM_KILLFOCUS || message == WM_CANCELMODE) {
        if (hotkey_capture.exchange(false, std::memory_order_acq_rel)) {
            invoke_native_panel_action(NativeAction::hotkey_received, 0);
        }
        std::scoped_lock lock(input_mutex);
        native_panel_on_screen = {};
        native_settings_on_screen = {};
        post_filters_on_screen.clear();
        native_search_on_screen = {};
        filter_menu_on_screen = {};
        filter_button_on_screen = {};
        native_search_hovered.store(false, std::memory_order_relaxed);
        panel_buttons = {};
        game_buttons = {};
        last_wheel = {};
        input.push_back({WM_KILLFOCUS, 0, {}});
    } else if (trade_map_visible()) {
        if (message == WM_SETCURSOR && LOWORD(detail) == HTCLIENT && native_panel_pointer_active()) {
            SetCursor(native_panel_cursor);
            return TRUE;
        }
        if (message == WM_INPUT && GET_RAWINPUT_CODE_WPARAM(value) == RIM_INPUT) {
            POINT pointer{};
            if (GetPhysicalCursorPos(&pointer) && route_raw_mouse(detail, pointer)) {
                // The foreground raw input message still needs Win32 cleanup.
                DefWindowProcW(hwnd, message, value, detail);
                return 0;
            }
        } else if (message >= WM_MOUSEMOVE && message <= WM_MOUSEHWHEEL) {
            POINT pointer{};
            if (GetPhysicalCursorPos(&pointer)) {
                if (message == WM_MOUSEMOVE && native_panel_pointer_active()) {
                    SetCursor(native_panel_cursor);
                }
                if (route_mouse(message, value, pointer)) {
                    return 0;
                }
            }
        }
    }
    return CallWindowProcW(game_proc, hwnd, message, value, detail);
}

void feed_input(const RECT& client) {
    auto& io = ImGui::GetIO();
    std::vector<Input> events;
    bool reset;
    {
        std::scoped_lock lock(input_mutex);
        events.swap(input);
        reset = std::exchange(reset_gui_input, false);
    }
    if (reset) {
        io.AddFocusEvent(false);
        for (int button = 0; button != 3; ++button) {
            io.AddMouseButtonEvent(button, false);
        }
    }
    for (const auto& event : events) {
        const auto message = event.message;
        if (message >= WM_MOUSEMOVE && message <= WM_MOUSEHWHEEL) {
            const auto pos = screen_to_overlay(event.screen, client, io.DisplaySize);
            io.AddMousePosEvent(pos.x, pos.y);
        }
        switch (message) {
            case WM_KILLFOCUS:
                io.AddFocusEvent(false);
                io.AddMouseButtonEvent(0, false);
                io.AddMouseButtonEvent(1, false);
                io.AddMouseButtonEvent(2, false);
                break;
            case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
                io.AddMouseButtonEvent(0, message != WM_LBUTTONUP);
                break;
            case WM_RBUTTONDOWN: case WM_RBUTTONUP: case WM_RBUTTONDBLCLK:
                io.AddMouseButtonEvent(1, message != WM_RBUTTONUP);
                break;
            case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MBUTTONDBLCLK:
                io.AddMouseButtonEvent(2, message != WM_MBUTTONUP);
                break;
            case WM_MOUSEWHEEL:
                io.AddMouseWheelEvent(0, static_cast<float>(GET_WHEEL_DELTA_WPARAM(event.value)) / WHEEL_DELTA);
                break;
            case WM_MOUSEHWHEEL:
                io.AddMouseWheelEvent(-static_cast<float>(GET_WHEEL_DELTA_WPARAM(event.value)) / WHEEL_DELTA, 0);
                break;
            default:
                break;
        }
    }
    POINT pointer{};
    if (GetPhysicalCursorPos(&pointer)) {
        const auto pos = screen_to_overlay(pointer, client, io.DisplaySize);
        io.AddMousePosEvent(pos.x, pos.y);
    }
    io.AddFocusEvent(GetForegroundWindow() == game_window);
}

bool wait_for_gpu() {
    if (!fence || !last_fence || fence->GetCompletedValue() >= last_fence) {
        return true;
    }
    const auto event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!event) {
        return false;
    }
    const auto wait = SUCCEEDED(fence->SetEventOnCompletion(last_fence, event)) &&
        WaitForSingleObject(event, INFINITE) == WAIT_OBJECT_0;
    CloseHandle(event);
    return wait;
}

void reset_render_targets() {
    if (context) {
        ImGui::SetCurrentContext(context);
    }
    if (renderer_ready) {
        ImGui_ImplDX12_Shutdown();
        renderer_ready = false;
    }
    frames.clear();
    commands.Reset();
    fence.Reset();
    rtv.Reset();
    srv.Reset();
    device.Reset();
    last_fence = 0;
}

bool initialize(IDXGISwapChain3* swap_chain) {
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(swap_chain->GetDesc(&desc)) || !desc.BufferCount ||
        FAILED(queue->GetDevice(IID_PPV_ARGS(&device)))) {
        return false;
    }
    D3D12_DESCRIPTOR_HEAP_DESC heap{};
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    heap.NumDescriptors = desc.BufferCount;
    if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&rtv)))) {
        return false;
    }
    heap.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    heap.NumDescriptors = 32;
    heap.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device->CreateDescriptorHeap(&heap, IID_PPV_ARGS(&srv))) ||
        FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)))) {
        return false;
    }
    free_descriptors.clear();
    for (UINT i = heap.NumDescriptors; i; --i) {
        free_descriptors.push_back(i - 1);
    }
    auto descriptor = rtv->GetCPUDescriptorHandleForHeapStart();
    const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    frames.resize(desc.BufferCount);
    for (UINT i = 0; i < desc.BufferCount; ++i) {
        auto& frame = frames[i];
        if (FAILED(swap_chain->GetBuffer(i, IID_PPV_ARGS(&frame.target))) ||
            FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&frame.allocator)))) {
            return false;
        }
        frame.descriptor = descriptor;
        const auto target = frame.target->GetDesc();
        frame.display_size = ImVec2(static_cast<float>(target.Width), static_cast<float>(target.Height));
        device->CreateRenderTargetView(frame.target.Get(), nullptr, descriptor);
        descriptor.ptr += stride;
    }
    if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         frames.front().allocator.Get(), nullptr, IID_PPV_ARGS(&commands))) ||
        FAILED(commands->Close())) {
        return false;
    }
    if (!context) {
        IMGUI_CHECKVERSION();
        context = ImGui::CreateContext();
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().LogFilename = nullptr;
        configure_trade_style();
    }
    ImGui::SetCurrentContext(context);
    if (!backend_ready) {
        backend_ready = ImGui_ImplWin32_Init(game_window);
        if (!backend_ready) {
            return false;
        }
        game_proc = reinterpret_cast<WNDPROC>(GetWindowLongPtrW(game_window, GWLP_WNDPROC));
        if (!game_proc || !SetWindowLongPtrW(game_window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&input_proc))) {
            ImGui_ImplWin32_Shutdown();
            backend_ready = false;
            return false;
        }
    }
    ImGui_ImplDX12_InitInfo info{};
    info.Device = device.Get();
    info.CommandQueue = queue.Get();
    info.NumFramesInFlight = static_cast<int>(frames.size());
    info.RTVFormat = desc.BufferDesc.Format;
    info.DSVFormat = DXGI_FORMAT_UNKNOWN;
    info.SrvDescriptorHeap = srv.Get();
    info.SrvDescriptorAllocFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
                                   D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
        IM_ASSERT(!free_descriptors.empty());
        const auto index = free_descriptors.back();
        free_descriptors.pop_back();
        const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        *cpu = srv->GetCPUDescriptorHandleForHeapStart();
        *gpu = srv->GetGPUDescriptorHandleForHeapStart();
        cpu->ptr += static_cast<SIZE_T>(index) * stride;
        gpu->ptr += static_cast<UINT64>(index) * stride;
    };
    info.SrvDescriptorFreeFn = [](ImGui_ImplDX12_InitInfo*, D3D12_CPU_DESCRIPTOR_HANDLE cpu,
                                  D3D12_GPU_DESCRIPTOR_HANDLE) {
        const auto start = srv->GetCPUDescriptorHandleForHeapStart().ptr;
        const auto stride = device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        free_descriptors.push_back(static_cast<UINT>((cpu.ptr - start) / stride));
    };
    renderer_ready = ImGui_ImplDX12_Init(&info);
    return renderer_ready;
}

std::string_view action_tooltip(NativeAction action, std::uint32_t value) {
    switch (action) {
        case NativeAction::minimize: return "Collapse or expand the trade panel";
        case NativeAction::section: {
            constexpr std::array hints{"Show horse cargo", "Show wagon cargo", "Show camp storage", "Show unpackaged goods"};
            return hints.at(value);
        }
        case NativeAction::cargo_filter: {
            constexpr std::array hints{"Select BUY for this cargo", "Select SELL for this cargo", "Select BUY and SELL for this cargo"};
            return hints.at(value);
        }
        case NativeAction::cargo_icon: case NativeAction::unpacked_icon: return "Find this good in the table";
        case NativeAction::post_filter: return "Select this post’s BUY and SELL offers";
        case NativeAction::cargo_page: return value == 0 ? "Previous page" : "Next page";
        case NativeAction::wagon_menu: return "Open or close the wagon list";
        case NativeAction::wagon_option: return "Select this wagon";
        case NativeAction::clear_search: return "Clear the search";
        case NativeAction::settings_open: return "Open overlay settings";
        case NativeAction::settings_minimize: return "Collapse or expand settings";
        case NativeAction::settings_cancel: return "Close settings and discard edits";
        case NativeAction::settings_apply: return "Save and apply settings";
        case NativeAction::font_smaller: return "Decrease this font size";
        case NativeAction::font_larger: return "Increase this font size";
        case NativeAction::font_reset: return "Restore the default font size";
        case NativeAction::medals_set: return "Set how many prices earn medals";
        case NativeAction::medals_reset: return "Restore the default price medals";
        case NativeAction::tabs_toggle: return "Toggle the overlay on this map tab";
        case NativeAction::tabs_reset: return "Restore the default map tabs";
        case NativeAction::reveal_toggle: return "Toggle prices at undiscovered posts";
        case NativeAction::select_all: return "Select BUY and SELL for matching goods";
        case NativeAction::select_side: return value == 0 ? "Select all available SELL actions" : "Select all available BUY actions";
        case NativeAction::selected_only: return "Toggle showing only selected goods";
        case NativeAction::stock_filter: {
            constexpr std::array hints{"Filter by horse cargo", "Filter by wagon cargo", "Filter by camp storage", "Filter by unpackaged goods"};
            return hints.at(value);
        }
        case NativeAction::availability_toggle: return "Toggle disabling unavailable trade actions";
        case NativeAction::hide_unavailable: return "Toggle hiding goods with no trade offers";
        case NativeAction::both_ways_only: return "Toggle showing goods you can buy and sell";
        case NativeAction::profit_route: return "Show or hide the best route on the map";
        case NativeAction::language_prev: return "Preview the previous language";
        case NativeAction::language_next: return "Preview the next language";
        case NativeAction::language_reset: return "Restore English";
        case NativeAction::hotkey_listen: return "Press a new key for the overlay";
        case NativeAction::filter_menu_toggle: return "Open or close list filters";
        case NativeAction::hotkey_received: case NativeAction::search_separator: case NativeAction::filter_menu_close: break;
    }
    return {};
}

void draw_native_panel(const RECT& client) {
    enum class Gesture { none, move, resize, scroll, move_settings };
    static auto gesture = Gesture::none;
    static ImVec2 start_position;
    static ImVec2 start_size;

    const auto frame = native_panel_frame();
    if (!frame) {
        std::scoped_lock lock(input_mutex);
        native_panel_on_screen = {};
        native_settings_on_screen = {};
        post_filters_on_screen.clear();
        native_search_on_screen = {};
        filter_menu_on_screen = {};
        filter_button_on_screen = {};
        native_search_hovered.store(false, std::memory_order_relaxed);
        gesture = Gesture::none;
        return;
    }
    const auto display = ImGui::GetIO().DisplaySize;
    const auto& viewport = frame->viewport;
    auto position = [&](const NativeRect& rect) {
        return ImVec2((rect[0] - viewport[0]) * display.x / viewport[2],
                      (rect[1] - viewport[1]) * display.y / viewport[3]);
    };
    auto extent = [&](const NativeRect& rect) {
        return ImVec2(rect[2] * display.x / viewport[2], rect[3] * display.y / viewport[3]);
    };
    const auto panel_start = position(frame->panel);
    const auto panel_size = extent(frame->panel);
    {
        const auto sx = static_cast<float>(client.right - client.left) / display.x;
        const auto sy = static_cast<float>(client.bottom - client.top) / display.y;
        std::scoped_lock lock(input_mutex);
        const auto screen_rect = [&](const NativeRect& rect) {
            if (rect[2] <= 0 || rect[3] <= 0) {
                return RECT{};
            }
            const auto start = position(rect);
            const auto size = extent(rect);
            return RECT{
                client.left + static_cast<LONG>(std::floor(start.x * sx)),
                client.top + static_cast<LONG>(std::floor(start.y * sy)),
                client.left + static_cast<LONG>(std::ceil((start.x + size.x) * sx)),
                client.top + static_cast<LONG>(std::ceil((start.y + size.y) * sy)),
            };
        };
        native_panel_on_screen = screen_rect(frame->panel);
        native_search_on_screen = screen_rect(frame->search);
        filter_menu_on_screen = screen_rect(frame->filter_menu);
        filter_button_on_screen = screen_rect(frame->filter_button);
        native_settings_on_screen = screen_rect(frame->settings);
        post_filters_on_screen.clear();
        for (const auto& action : frame->post_actions) {
            post_filters_on_screen.push_back(screen_rect(action.bounds));
        }
    }
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    constexpr ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
        ImGuiWindowFlags_NoFocusOnAppearing;
    std::string_view tooltip_key;
    std::optional<std::uint32_t> tooltip_item;
    const auto hit = [&](const char* id, const NativeRect& rect, std::string_view hint) {
        if (rect[2] <= 0 || rect[3] <= 0) {
            return false;
        }
        ImGui::SetCursorScreenPos(position(rect));
        const bool pressed = ImGui::InvisibleButton(id, extent(rect));
        if (!hint.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoSharedDelay)) {
            tooltip_key = hint;
            tooltip_item.reset();
        }
        return pressed;
    };
    const auto draw_actions = [&](const std::vector<NativeActionHit>& actions) {
        for (const auto& action : actions) {
            ImGui::PushID(static_cast<int>(action.action));
            ImGui::PushID(static_cast<int>(action.value));
            if (hit("##Action", action.bounds, action_tooltip(action.action, action.value))) {
                invoke_native_panel_action(action.action, action.value);
            }
            if (action.action == NativeAction::unpacked_icon &&
                ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal | ImGuiHoveredFlags_NoSharedDelay)) {
                tooltip_item = action.value;
            }
            ImGui::PopID();
            ImGui::PopID();
        }
    };
    const bool settings_visible = frame->settings[2] > 0 && frame->settings[3] > 0;
    const auto settings_pos = position(frame->settings);
    const auto settings_size = extent(frame->settings);
    const auto mouse = ImGui::GetIO().MousePos;
    const bool settings_hovered = settings_visible && mouse.x >= settings_pos.x && mouse.y >= settings_pos.y &&
        mouse.x < settings_pos.x + settings_size.x && mouse.y < settings_pos.y + settings_size.y;
    const auto filter_pos = position(frame->filter_menu);
    const auto filter_size = extent(frame->filter_menu);
    const bool filter_visible = filter_size.x > 0 && filter_size.y > 0;
    const bool filter_hovered = filter_visible && mouse.x >= filter_pos.x && mouse.y >= filter_pos.y &&
        mouse.x < filter_pos.x + filter_size.x && mouse.y < filter_pos.y + filter_size.y;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1, 1));
    for (const auto& action : frame->post_actions) {
        ImGui::SetNextWindowPos(position(action.bounds));
        ImGui::SetNextWindowSize(extent(action.bounds));
        const auto id = "##NativeTradePost" + std::to_string(action.value);
        if (ImGui::Begin(id.c_str(), nullptr, flags | ImGuiWindowFlags_NoBringToFrontOnFocus)) {
            if (hit("##PostFilter", action.bounds, action_tooltip(action.action, action.value))) {
                invoke_native_panel_action(action.action, action.value);
            }
        }
        ImGui::End();
    }
    ImGui::PopStyleVar();
    ImGui::SetNextWindowPos(panel_start);
    ImGui::SetNextWindowSize(panel_size);
    if (ImGui::Begin("##NativeTradeControls", nullptr, flags | ((settings_hovered || filter_hovered) ? ImGuiWindowFlags_NoInputs : 0))) {
        auto begin_gesture = [&](const char* id, const NativeRect& rect, Gesture next, std::string_view hint) {
            if (rect[2] <= 0 || rect[3] <= 0) {
                return;
            }
            hit(id, rect, hint);
            if (ImGui::IsItemActivated()) {
                gesture = next;
                start_position = panel_start;
                start_size = panel_size;
            }
        };

        begin_gesture("##Drag", frame->header, Gesture::move, "Drag to move the trade panel");
        begin_gesture("##Resize", frame->resize, Gesture::resize, "Drag to resize the trade panel");
        begin_gesture("##Scroll", frame->track, Gesture::scroll, "Drag to scroll the goods list");
        hit("##ProfitHeading", frame->profit_heading, "Max Profit");
        hit("##Search", frame->search, "Find a trade good");
        if (gesture != Gesture::none && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            gesture = Gesture::none;
        }
        const auto delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
        if (gesture == Gesture::move) {
            const auto x = std::clamp(start_position.x + delta.x, 0.0f, std::max(0.0f, display.x - start_size.x));
            const auto y = std::clamp(start_position.y + delta.y, 0.0f, std::max(0.0f, display.y - start_size.y));
            move_native_panel(x / display.x, y / display.y);
        } else if (gesture == Gesture::resize) {
            const auto grip = extent(frame->resize);
            resize_native_panel(std::min(start_size.x + delta.x, display.x - start_position.x) * 14.0f / grip.x,
                                std::min(start_size.y + delta.y, display.y - start_position.y) * 14.0f / grip.y);
        } else if (gesture == Gesture::scroll && frame->max_first_row) {
            const auto top = position(frame->track).y;
            const auto travel = extent(frame->track).y - extent(frame->resize).y * 30.0f / 14.0f;
            if (travel > 0) {
                seek_native_panel((ImGui::GetIO().MousePos.y - top - (extent(frame->track).y - travel) * .5f) / travel);
            }
        }

        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) && gesture == Gesture::none) {
            const auto wheel = ImGui::GetIO().MouseWheel;
            if (wheel != 0) {
                scroll_native_panel(static_cast<int>(std::copysign(std::max(1.0f, std::round(std::abs(wheel) * 3)), -wheel)));
            }
        }
        if (hit("##NativeClear", frame->clear, "Clear all BUY and SELL selections")) {
            clear_trade_filters();
        }
        for (const auto& filter : frame->filters) {
            ImGui::PushID(static_cast<int>(filter.item) * 2 + filter.side);
            if (hit("##Toggle", filter.bounds, filter.side == 0 ? "Toggle sell prices for this good" : "Toggle buy prices for this good")) {
                toggle_trade_filter(filter.item, filter.side);
            }
            ImGui::PopID();
        }
        draw_actions(frame->actions);
    }
    ImGui::End();
    if (filter_visible) {
        ImGui::SetNextWindowPos(filter_pos);
        ImGui::SetNextWindowSize(filter_size);
        if (ImGui::Begin("##NativeTradeListFilters", nullptr,
                         flags | (settings_hovered ? ImGuiWindowFlags_NoInputs : 0))) {
            draw_actions(frame->filter_actions);
        }
        ImGui::End();
    }
    if (settings_visible) {
        ImGui::SetNextWindowPos(settings_pos);
        ImGui::SetNextWindowSize(settings_size);
        if (ImGui::Begin("##NativeTradeSettings", nullptr, flags)) {
            hit("##SettingsDrag", frame->settings_header, "Drag to move settings");
            if (frame->settings_header[2] > 0 && frame->settings_header[3] > 0 && ImGui::IsItemActivated()) {
                gesture = Gesture::move_settings;
                start_position = settings_pos;
                start_size = settings_size;
            }
            if (gesture == Gesture::move_settings) {
                if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
                    const auto delta = ImGui::GetMouseDragDelta(ImGuiMouseButton_Left, 0.0f);
                    const auto x = std::clamp(start_position.x + delta.x, 0.0f, std::max(0.0f, display.x - start_size.x));
                    const auto y = std::clamp(start_position.y + delta.y, 0.0f, std::max(0.0f, display.y - start_size.y));
                    move_native_settings(x / display.x, y / display.y);
                } else {
                    gesture = Gesture::none;
                }
            }
            draw_actions(frame->settings_actions);
        }
        ImGui::End();
    }
    if (tooltip_key.empty() || gesture != Gesture::none || ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        show_native_tooltip({}, 0.0f, 0.0f);
    } else {
        const auto tooltip_size = extent({0, 0, 460, 28});
        const auto offset = extent({0, 0, 14, 18});
        const auto x = std::clamp(mouse.x + offset.x, 0.0f, std::max(0.0f, display.x - tooltip_size.x - offset.x));
        const auto y = mouse.y + offset.y + tooltip_size.y <= display.y ?
            mouse.y + offset.y : std::max(0.0f, mouse.y - offset.y - tooltip_size.y);
        const auto& caption = tooltip_item ? trade_unpacked_name(*tooltip_item, frame->locale) :
            trade_locale_text(tooltip_key, frame->locale);
        show_native_tooltip(caption, x / display.x, y / display.y);
    }
    ImGui::PopStyleVar();
}

void render(IDXGISwapChain* base, UINT flags) {
    if (base != active_chain || (flags & DXGI_PRESENT_TEST)) {
        return;
    }
    if (!queue || GetForegroundWindow() != game_window) {
        clear_input();
        return;
    }
    const auto key = overlay_key.load(std::memory_order_acquire);
    const bool down = (GetAsyncKeyState(static_cast<int>(key)) & 0x8000) != 0;
    const auto captured = captured_key.load(std::memory_order_acquire);
    if (captured && (GetAsyncKeyState(static_cast<int>(captured)) & 0x8000) == 0) {
        captured_key.store(0, std::memory_order_release);
    }
    if (down && !hotkey_down && key == last_hotkey && key != captured &&
        !hotkey_capture.load(std::memory_order_acquire)) {
        toggle_trade_overlay();
    }
    last_hotkey = key;
    hotkey_down = down;
    if (!trade_overlay_enabled() || !trade_map_visible()) {
        set_trade_hotkey_capture(false);
        clear_input();
        return;
    }
    const auto view = trade_view();
    RECT client{};
    if (!view || !client_pixels(game_window, client)) {
        clear_input();
        return;
    }
    ComPtr<IDXGISwapChain3> swap_chain;
    if (FAILED(base->QueryInterface(IID_PPV_ARGS(&swap_chain)))) {
        return;
    }
    if (!renderer_ready && !initialize(swap_chain.Get())) {
        reset_render_targets();
        report(L"TRADE_DX12_INITIALIZE_FAILED");
        active_chain = nullptr;
        return;
    }
    auto& frame = frames.at(swap_chain->GetCurrentBackBufferIndex());
    if (frame.fence && fence->GetCompletedValue() < frame.fence) {
        return;
    }
    ImGui::SetCurrentContext(context);
    ImGui_ImplDX12_NewFrame();
    ImGui_ImplWin32_NewFrame();
    // DXGI can stretch the back buffer to a differently sized client area.
    // Use back-buffer pixels for both drawing and the client-to-overlay transform.
    ImGui::GetIO().DisplaySize = frame.display_size;
    feed_input(client);
    ImGui::NewFrame();
    draw_native_panel(client);
    ImGui::Render();
    if (FAILED(frame.allocator->Reset()) || FAILED(commands->Reset(frame.allocator.Get(), nullptr))) {
        report(L"TRADE_DX12_COMMAND_RESET_FAILED");
        active_chain = nullptr;
        return;
    }
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource = frame.target.Get();
    barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    commands->ResourceBarrier(1, &barrier);
    commands->OMSetRenderTargets(1, &frame.descriptor, FALSE, nullptr);
    ID3D12DescriptorHeap* heaps[]{srv.Get()};
    commands->SetDescriptorHeaps(1, heaps);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), commands.Get());
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    commands->ResourceBarrier(1, &barrier);
    if (FAILED(commands->Close())) {
        report(L"TRADE_DX12_COMMAND_CLOSE_FAILED");
        active_chain = nullptr;
        return;
    }
    ID3D12CommandList* lists[]{commands.Get()};
    queue->ExecuteCommandLists(1, lists);
    if (FAILED(queue->Signal(fence.Get(), ++last_fence))) {
        report(L"TRADE_DX12_FENCE_SIGNAL_FAILED");
        active_chain = nullptr;
        return;
    }
    frame.fence = last_fence;
    if (!logged_first_frame) {
        report(L"TRADE_ASI_FIRST_FRAME");
        logged_first_frame = true;
    }
}

HRESULT STDMETHODCALLTYPE present_hook(IDXGISwapChain* chain, UINT interval, UINT flags) {
    if (inside_present) {
        return present_original(chain, interval, flags);
    }
    inside_present = true;
    {
        std::scoped_lock lock(render_mutex);
        render(chain, flags);
    }
    const auto result = present_original(chain, interval, flags);
    inside_present = false;
    return result;
}

HRESULT STDMETHODCALLTYPE present1_hook(IDXGISwapChain1* chain, UINT interval, UINT flags,
                                        const DXGI_PRESENT_PARAMETERS* parameters) {
    if (inside_present) {
        return present1_original(chain, interval, flags, parameters);
    }
    inside_present = true;
    {
        std::scoped_lock lock(render_mutex);
        render(chain, flags);
    }
    const auto result = present1_original(chain, interval, flags, parameters);
    inside_present = false;
    return result;
}

HRESULT STDMETHODCALLTYPE resize_hook(IDXGISwapChain* chain, UINT count, UINT width, UINT height,
                                      DXGI_FORMAT format, UINT flags) {
    std::scoped_lock lock(render_mutex);
    if (chain == active_chain) {
        if (!wait_for_gpu()) {
            return DXGI_ERROR_DEVICE_REMOVED;
        }
        reset_render_targets();
    }
    return resize_original(chain, count, width, height, format, flags);
}

HRESULT STDMETHODCALLTYPE resize1_hook(IDXGISwapChain3* chain, UINT count, UINT width, UINT height,
                                       DXGI_FORMAT format, UINT flags, const UINT* masks, IUnknown* const* queues) {
    std::scoped_lock lock(render_mutex);
    if (chain == active_chain) {
        if (!wait_for_gpu()) {
            return DXGI_ERROR_DEVICE_REMOVED;
        }
        reset_render_targets();
    }
    return resize1_original(chain, count, width, height, format, flags, masks, queues);
}

template<typename Callback>
bool add_hook(void* target, Callback callback, Callback& original) {
    void* trampoline = nullptr;
    if (MH_CreateHook(target, reinterpret_cast<void*>(callback), &trampoline) != MH_OK) {
        return false;
    }
    original = reinterpret_cast<Callback>(trampoline);
    if (MH_QueueEnableHook(target) != MH_OK || MH_ApplyQueued() != MH_OK) {
        MH_RemoveHook(target);
        original = nullptr;
        return false;
    }
    return true;
}

void track(IUnknown* candidate, HWND hwnd, IDXGISwapChain* base) {
    if (!candidate || !base || !game_window_matches(hwnd)) {
        return;
    }
    ComPtr<ID3D12CommandQueue> direct;
    ComPtr<IDXGISwapChain3> swap_chain;
    if (FAILED(candidate->QueryInterface(IID_PPV_ARGS(&direct))) ||
        direct->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT ||
        FAILED(base->QueryInterface(IID_PPV_ARGS(&swap_chain)))) {
        return;
    }
    std::scoped_lock lock(render_mutex);
    if (active_chain == base) {
        return;
    }
    if (game_window && hwnd != game_window) {
        report(L"TRADE_DX12_WINDOW_REPLACED");
        return;
    }
    auto** methods = *reinterpret_cast<void***>(swap_chain.Get());
    if (!present_original &&
        (!add_hook(methods[8], &present_hook, present_original) ||
         !add_hook(methods[13], &resize_hook, resize_original) ||
         !add_hook(methods[22], &present1_hook, present1_original) ||
         !add_hook(methods[39], &resize1_hook, resize1_original))) {
        report(L"TRADE_DX12_SWAP_CHAIN_HOOK_FAILED");
        return;
    }
    if (!wait_for_gpu()) {
        return;
    }
    reset_render_targets();
    active_chain = base;
    game_window = hwnd;
    queue = std::move(direct);
    report(L"TRADE_DX12_GAME_SWAP_CHAIN");
}

HRESULT STDMETHODCALLTYPE create_hook(IDXGIFactory* factory, IUnknown* device_arg, DXGI_SWAP_CHAIN_DESC* desc,
                                      IDXGISwapChain** chain) {
    const auto result = create_original(factory, device_arg, desc, chain);
    if (SUCCEEDED(result) && desc && chain) {
        track(device_arg, desc->OutputWindow, *chain);
    }
    return result;
}

HRESULT STDMETHODCALLTYPE create_for_window_hook(IDXGIFactory2* factory, IUnknown* device_arg, HWND hwnd,
                                                 const DXGI_SWAP_CHAIN_DESC1* desc,
                                                 const DXGI_SWAP_CHAIN_FULLSCREEN_DESC* fullscreen,
                                                 IDXGIOutput* output, IDXGISwapChain1** chain) {
    const auto result = create_for_window_original(factory, device_arg, hwnd, desc, fullscreen, output, chain);
    if (SUCCEEDED(result) && chain) {
        track(device_arg, hwnd, *chain);
    }
    return result;
}

}  // namespace

HCURSOR load_native_panel_cursor() {
    native_panel_cursor = LoadCursorFromFileW(asset_path(L"BetterTradeMapCursor.ani").c_str());
    return native_panel_cursor;
}

bool native_panel_pointer_active() {
    POINT pointer{};
    if (!trade_map_visible() || !trade_overlay_enabled() || !GetPhysicalCursorPos(&pointer)) {
        return false;
    }
    std::scoped_lock lock(input_mutex);
    return PtInRect(&native_panel_on_screen, pointer) || PtInRect(&native_settings_on_screen, pointer) ||
        PtInRect(&filter_menu_on_screen, pointer) || std::ranges::any_of(post_filters_on_screen, [&](const RECT& rect) { return PtInRect(&rect, pointer); });
}

bool native_search_pointer_active() {
    return native_search_hovered.load(std::memory_order_relaxed) && trade_overlay_enabled() && trade_map_visible();
}

void report_trade_ui(const wchar_t* line) {
    report(line);
}

bool trade_names_ready() {
    return names_loaded.load(std::memory_order_acquire);
}

void set_trade_hotkey(unsigned key) {
    overlay_key.store(key, std::memory_order_release);
}
void set_trade_hotkey_capture(bool enabled) {
    hotkey_capture.store(enabled, std::memory_order_release);
}
bool trade_hotkey_capture_active() {
    return hotkey_capture.load(std::memory_order_acquire);
}

bool install_trade_renderer() {
    names_loaded = load_trade_locale(asset_path(L"BetterTradeMapLocale.tsv"));
    if (!names_loaded) {
        report_trade_ui(L"TRADE_LOCALIZATION_UNAVAILABLE");
        return false;
    }
    TradeSettings loaded;
    if (!load_trade_settings(loaded)) {
        report_trade_ui(L"TRADE_SETTINGS_LOAD_FAILED");
        return false;
    }
    set_trade_hotkey(loaded.hotkey);
    if (!load_cargo_carriers(asset_path(L"BetterTradeMapCarriers.tsv").c_str())) {
        report_trade_ui(L"TRADE_CARGO_CARRIERS_UNAVAILABLE");
        return false;
    }
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        report(L"TRADE_DXGI_FACTORY_FAILED");
        return false;
    }
    auto** methods = *reinterpret_cast<void***>(factory.Get());
    const bool installed = add_hook(methods[10], &create_hook, create_original) &&
        add_hook(methods[15], &create_for_window_hook, create_for_window_original);
    report(installed ? L"TRADE_DXGI_HOOK_READY" : L"TRADE_DXGI_HOOK_FAILED");
    return installed;
}

}  // namespace trade_map
