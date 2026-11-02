#include "splitscreen_service.h"
#include "splitscreen_model.h"
#include "Engine/Core/Hooks/hooks.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/launcher_support.h"
#include "Engine/Core/Platform/memory.h"
#include "Engine/Core/Platform/path_text.h"
#include "Engine/Game/Multiplayer/session_tools.h"
#include "Extension/Progression/local_challenge_runtime.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/UI/Overlay/overlay_internal.h"
#include "Extension/UI/Overlay/input_capture.h"
#include "Engine/Game/Build/addresses.h"
#include "Engine/Game/Build/20260929/localization.h"
#include "Engine/Game/Build/20260929/local_native_settings.h"
#include "Extension/Settings/local_native_settings.h"
#include "Extension/Settings/named_settings.h"
#include <fstream>
#include <map>
#include <intrin.h>

#pragma intrinsic(_ReturnAddress)

#include <Windows.h>
#include <XInput.h>
#include <Psapi.h>
#include <winternl.h>

#ifndef PROCESS_POWER_THROTTLING_CURRENT_VERSION
typedef struct _PROCESS_POWER_THROTTLING_STATE {
    ULONG Version;
    ULONG ControlMask;
    ULONG StateMask;
} PROCESS_POWER_THROTTLING_STATE, *PPROCESS_POWER_THROTTLING_STATE;
#define PROCESS_POWER_THROTTLING_CURRENT_VERSION 1
#define PROCESS_POWER_THROTTLING_EXECUTION_SPEED 0x1
#define PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION 0x4
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace dingosdk::splitscreen {
namespace {

void start_protoinput_focus_loop() noexcept;
void stop_protoinput_focus_loop() noexcept;
HWND get_effective_game_window() noexcept;

using PFN_XInputGetState = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using PFN_XInputSetState = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
using PFN_GetForegroundWindow = HWND(WINAPI*)();
using PFN_GetActiveWindow = HWND(WINAPI*)();
using PFN_GetFocus = HWND(WINAPI*)();
using PFN_IsIconic = BOOL(WINAPI*)(HWND);

PFN_XInputSetState original_xinput_set_state = nullptr;
PFN_GetForegroundWindow original_get_foreground_window = nullptr;
PFN_GetActiveWindow original_get_active_window = nullptr;
PFN_GetFocus original_get_focus = nullptr;
PFN_IsIconic original_is_iconic = nullptr;

PFN_XInputGetState get_xinput_fn() noexcept {
    static const auto fn = []() -> PFN_XInputGetState {
        for (const auto name : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
            const auto mod = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
            if (!mod) continue;
            const auto proc = reinterpret_cast<PFN_XInputGetState>(GetProcAddress(mod, "XInputGetState"));
            if (proc) return proc;
        }
        return nullptr;
    }();
    return fn;
}

// Lock-free atomics for high-frequency engine hooks (window_proc, focus hooks, and XInput polls)
std::atomic<bool> g_unfocused_render_enabled{false};
std::atomic<bool> g_pad_active{true};
std::atomic<bool> g_is_guest{false};
std::atomic<bool> g_verbose_logging{true};
std::atomic<bool> g_show_fps{false};
std::atomic<std::uint32_t> g_p1_pad{0};
std::atomic<std::uint32_t> g_guest_pad{1};
std::atomic<HWND> g_host_window{nullptr};
std::atomic<HWND> g_child_window{nullptr};
std::atomic<HWND> g_backdrop_window{nullptr};
std::atomic<HWND> g_banner_window{nullptr};

struct ServiceContext {
    std::recursive_mutex mutex;
    std::uintptr_t base{0};
    bool initialized{false};
    bool enabled{true}; // Enabled by default in ReSkate splitscreen mod
    bool verbose_logging{true};
    Layout layout{Layout::horizontal};
    bool preserve_aspect_ratio{true}; // Default to 16:9 preserved (undistorted aspect ratio)
    AudioMode audio_mode{AudioMode::full_both}; // Default to both instances simultaneous stereo audio

    // Controller slot routing (0..3)
    std::uint32_t p1_pad{0};
    std::uint32_t p2_pad{1};

    // Instance identification and role (Multi-Instance architecture)
    bool is_guest{false};
    std::uint32_t guest_slot{0};
    std::uint32_t guest_pad_slot{1};
    bool loopback_mode{false};

    // Win32 Job Object for automated child process lifecycle (Decision 39)
    HANDLE job_object{nullptr};

    // Secondary process tracking (Slice 1.1)
    HANDLE child_process{nullptr};
    HANDLE child_thread{nullptr};
    DWORD child_pid{0};
    std::atomic<bool> is_spawning{false};

    // Window management & tiling tracking (Slice 1.2)
    HWND host_window{nullptr};
    HWND child_window{nullptr};
    RECT original_host_rect{};
    LONG_PTR original_host_style{0};
    bool original_placement_saved{false};
    bool windows_tiled{false};
    std::atomic<bool> pending_restore_host{false};
    std::atomic<bool> pending_tile_windows{false};

    // Temporary loading placeholder window on Viewport 2 (Slice 1.4, Decision 41)
    HWND banner_window{nullptr};
    HWND backdrop_window{nullptr};

    // Controller join monitor (Slice 1.7: Two-Step "Press START to Join", Decision 55)
    JoinPromptStateMachine join_prompt;
    std::uint64_t tick_count{0};

    // Graphics optimization (Slice 1.8, Decision 56)
    bool optimize_graphics{true};
    std::string graphics_preset{"Low"};
    std::vector<std::string> discovered_presets;
    bool graphics_overridden{false};
    bool preset_apply_pending{false};
    std::atomic<bool> pending_preset_update{false};
    std::vector<std::pair<std::string, std::string>> saved_graphics_settings;

    // Performance & FPS counter
    bool show_fps{false};
    std::atomic<bool> pending_fps_update{false};

    // HDR Inheritance
    bool hdr_enabled{false};

    // Cross-instance IPC (Slice 1.8 refinement)
    HANDLE ipc_file{nullptr};
    SplitscreenIPCState* ipc_state{nullptr};
    std::uint32_t last_ipc_sequence{0};
};

ServiceContext& ctx() noexcept {
    static ServiceContext instance;
    return instance;
}

template <typename... Args>
void log_verbose(std::format_string<Args...> fmt, Args&&... args) {
    auto& c = ctx();
    if (!c.verbose_logging) return;
    try {
        logging::log(logging::Level::info, logging::Channel::runtime, fmt, std::forward<Args>(args)...);
    } catch (...) {}
}

void sync_atomics(const ServiceContext& c) noexcept {
    const bool unfocused = c.is_guest || c.enabled;
    g_unfocused_render_enabled.store(unfocused, std::memory_order_relaxed);
    g_pad_active.store(c.enabled || c.is_guest, std::memory_order_relaxed);
    g_is_guest.store(c.is_guest, std::memory_order_relaxed);
    g_verbose_logging.store(c.verbose_logging, std::memory_order_relaxed);
    g_show_fps.store(c.show_fps, std::memory_order_relaxed);
    g_p1_pad.store(c.p1_pad, std::memory_order_relaxed);
    g_guest_pad.store(c.is_guest ? c.guest_pad_slot : c.p2_pad, std::memory_order_relaxed);
    g_host_window.store(c.host_window, std::memory_order_relaxed);
    g_child_window.store(c.child_window, std::memory_order_relaxed);
    g_backdrop_window.store(c.backdrop_window, std::memory_order_relaxed);
    g_banner_window.store(c.banner_window, std::memory_order_relaxed);
    if (unfocused) {
        start_protoinput_focus_loop();
    } else {
        stop_protoinput_focus_loop();
    }
}

// Banner window procedure for Viewport 2 loading placeholder
LRESULT CALLBACK banner_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) {
        return 0;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT r;
        GetClientRect(hwnd, &r);
        HBRUSH bg = CreateSolidBrush(RGB(15, 17, 23));
        FillRect(hdc, &r, bg);
        DeleteObject(bg);

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(0, 210, 255));
        HFONT font = CreateFontW(28, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Arial");
        HGDIOBJ old_font = SelectObject(hdc, font);

        RECT text_rect = r;
        text_rect.top = (r.bottom - r.top) / 2 - 35;
        DrawTextW(hdc, L"PLAYER 2 JOINING...", -1, &text_rect, DT_CENTER | DT_SINGLELINE);

        SetTextColor(hdc, RGB(180, 180, 180));
        HFONT sub_font = CreateFontW(18, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Arial");
        SelectObject(hdc, sub_font);

        RECT sub_rect = r;
        sub_rect.top = text_rect.top + 40;
        DrawTextW(hdc, L"Initializing secondary instance and loopback session...", -1, &sub_rect, DT_CENTER | DT_SINGLELINE);

        SelectObject(hdc, old_font);
        DeleteObject(font);
        DeleteObject(sub_font);

        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void register_banner_class() noexcept {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc{sizeof(WNDCLASSEXW)};
    wc.lpfnWndProc = banner_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ReSkateSplitscreenBanner";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    registered = true;
}

void create_loading_banner_window(ServiceContext& c, const ViewportRect& vp, int monitor_left, int monitor_top) noexcept {
    if (c.banner_window) return;
    register_banner_class();
    c.banner_window = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW,
        L"ReSkateSplitscreenBanner",
        L"Player 2 Joining...",
        WS_POPUP | WS_VISIBLE,
        monitor_left + static_cast<int>(vp.x),
        monitor_top + static_cast<int>(vp.y),
        static_cast<int>(vp.width),
        static_cast<int>(vp.height),
        nullptr,
        nullptr,
        GetModuleHandleW(nullptr),
        nullptr);
    g_banner_window.store(c.banner_window, std::memory_order_relaxed);
    if (c.banner_window) {
        UpdateWindow(c.banner_window);
    }
}

void destroy_loading_banner(ServiceContext& c) noexcept {
    if (c.banner_window) {
        ShowWindow(c.banner_window, SW_HIDE);
        if (GetWindowThreadProcessId(c.banner_window, nullptr) == GetCurrentThreadId()) {
            DestroyWindow(c.banner_window);
        } else {
            PostMessageW(c.banner_window, WM_CLOSE, 0, 0);
        }
        c.banner_window = nullptr;
        g_banner_window.store(nullptr, std::memory_order_relaxed);
    }
}

// Stylized backdrop window matching Skate's pause menu aesthetic (rich dark slate) to frame 16:9 viewports cleanly
LRESULT CALLBACK backdrop_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT r;
        GetClientRect(hwnd, &r);
        // Skate pause menu background: deep rich charcoal/navy (#0e1218 / RGB(14, 18, 24))
        HBRUSH bg = CreateSolidBrush(RGB(14, 18, 24));
        FillRect(hdc, &r, bg);
        DeleteObject(bg);

        // Subtle sleek divider framing
        HPEN border_pen = CreatePen(PS_SOLID, 1, RGB(28, 36, 48));
        HGDIOBJ old_pen = SelectObject(hdc, border_pen);
        MoveToEx(hdc, r.left, (r.top + r.bottom) / 2, nullptr);
        LineTo(hdc, r.right, (r.top + r.bottom) / 2);
        MoveToEx(hdc, (r.left + r.right) / 2, r.top, nullptr);
        LineTo(hdc, (r.left + r.right) / 2, r.bottom);
        SelectObject(hdc, old_pen);
        DeleteObject(border_pen);

        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void register_backdrop_class() noexcept {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc{sizeof(WNDCLASSEXW)};
    wc.lpfnWndProc = backdrop_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ReSkateSplitscreenBackdrop";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);
    registered = true;
}

void create_backdrop_window(ServiceContext& c, const RECT& mon_rect) noexcept {
    if (c.backdrop_window) return;
    register_backdrop_class();
    c.backdrop_window = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        L"ReSkateSplitscreenBackdrop",
        L"",
        WS_POPUP,
        mon_rect.left,
        mon_rect.top,
        mon_rect.right - mon_rect.left,
        mon_rect.bottom - mon_rect.top,
        nullptr,
        nullptr,
        GetModuleHandleW(nullptr),
        nullptr);
    g_backdrop_window.store(c.backdrop_window, std::memory_order_relaxed);
    if (c.backdrop_window) {
        SetWindowPos(c.backdrop_window, HWND_TOP, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
}

void destroy_backdrop_window(ServiceContext& c) noexcept {
    if (c.backdrop_window) {
        ShowWindow(c.backdrop_window, SW_HIDE);
        if (GetWindowThreadProcessId(c.backdrop_window, nullptr) == GetCurrentThreadId()) {
            DestroyWindow(c.backdrop_window);
        } else {
            PostMessageW(c.backdrop_window, WM_CLOSE, 0, 0);
        }
        c.backdrop_window = nullptr;
        g_backdrop_window.store(nullptr, std::memory_order_relaxed);
    }
}

// Creates the Win32 Job Object configured with KILL_ON_JOB_CLOSE (Decision 39)
HANDLE create_child_job_object() noexcept {
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (!job) {
        logging::write(logging::Level::error, logging::Channel::runtime,
            "[Splitscreen] Failed to create Win32 Job Object");
        return nullptr;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        logging::write(logging::Level::error, logging::Channel::runtime,
            "[Splitscreen] Failed to set Job Object extended limits");
        CloseHandle(job);
        return nullptr;
    }
    return job;
}

// Finds the top-level main window belonging to the current process
HWND find_current_process_window() noexcept {
    auto& c = ctx();
    if (c.host_window && IsWindow(c.host_window) && c.host_window != c.backdrop_window && c.host_window != c.banner_window) {
        return c.host_window;
    }

    const HWND overlay_wnd = overlay::detail::state().window.load(std::memory_order_relaxed);
    if (overlay_wnd && IsWindow(overlay_wnd) && overlay_wnd != c.backdrop_window && overlay_wnd != c.banner_window) {
        if (!c.host_window) c.host_window = overlay_wnd;
        return overlay_wnd;
    }

    static std::atomic<HWND> s_cached_process_window{nullptr};
    HWND cached = s_cached_process_window.load(std::memory_order_relaxed);
    if (cached && IsWindow(cached) && cached != c.backdrop_window && cached != c.banner_window) return cached;

    const DWORD current_pid = GetCurrentProcessId();
    struct EnumData {
        DWORD target_pid;
        HWND result_hwnd;
    } data{current_pid, nullptr};

    EnumWindows([](HWND hwnd, LPARAM lparam) -> BOOL {
        auto* d = reinterpret_cast<EnumData*>(lparam);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == d->target_pid && IsWindowVisible(hwnd)) {
            wchar_t class_name[256]{};
            GetClassNameW(hwnd, class_name, 256);
            if (wcscmp(class_name, L"ReSkateSplitscreenBanner") == 0 ||
                wcscmp(class_name, L"ReSkateSplitscreenBackdrop") == 0) return TRUE;

            if (wcscmp(class_name, L"Skate") == 0) {
                d->result_hwnd = hwnd;
                return FALSE;
            }

            RECT r{};
            GetClientRect(hwnd, &r);
            if (r.right - r.left > 200 && r.bottom - r.top > 200) {
                d->result_hwnd = hwnd;
                return FALSE;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&data));

    if (data.result_hwnd) {
        s_cached_process_window.store(data.result_hwnd, std::memory_order_relaxed);
        if (!c.host_window) c.host_window = data.result_hwnd;
    }
    return data.result_hwnd;
}

// Finds top-level window belonging to child process
HWND find_child_process_window(DWORD child_pid) noexcept {
    if (!child_pid) return nullptr;
    auto& c = ctx();
    if (c.child_window && IsWindow(c.child_window)) return c.child_window;

    const bool verbose = c.verbose_logging;
    struct EnumData {
        DWORD target_pid;
        HWND result_hwnd;
        bool verbose;
    } data{child_pid, nullptr, verbose};

    EnumWindows([](HWND hwnd, LPARAM lparam) -> BOOL {
        auto* d = reinterpret_cast<EnumData*>(lparam);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == d->target_pid) {
            wchar_t class_name[256]{};
            wchar_t title[256]{};
            GetClassNameW(hwnd, class_name, 256);
            GetWindowTextW(hwnd, title, 256);
            const bool visible = IsWindowVisible(hwnd) != FALSE;
            RECT r{};
            GetClientRect(hwnd, &r);
            if (d->verbose) {
                logging::log(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] [Verbose] EnumWindows for PID {}: HWND={:#x}, class=\"{}\", title=\"{}\", visible={}, rect=({},{},{},{})",
                    pid, reinterpret_cast<std::uintptr_t>(hwnd), path_utf8(class_name), path_utf8(title), visible,
                    r.left, r.top, r.right - r.left, r.bottom - r.top);
            }
            if (wcscmp(class_name, L"ReSkateSplitscreenBanner") == 0 ||
                wcscmp(class_name, L"ReSkateSplitscreenBackdrop") == 0) return TRUE;

            if (wcscmp(class_name, L"Skate") == 0 && visible) {
                d->result_hwnd = hwnd;
                return FALSE;
            }

            if (visible && (r.right - r.left > 200) && (r.bottom - r.top > 200)) {
                d->result_hwnd = hwnd;
                return FALSE;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&data));

    if (data.result_hwnd) {
        c.child_window = data.result_hwnd;
    }
    return data.result_hwnd;
}

// Enumerate attached physical displays
std::vector<RECT> enumerate_monitors() noexcept {
    std::vector<RECT> monitors;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR, HDC, LPRECT lprc, LPARAM dwData) -> BOOL {
        auto* list = reinterpret_cast<std::vector<RECT>*>(dwData);
        list->push_back(*lprc);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&monitors));
    return monitors;
}

void make_borderless(HWND hwnd) noexcept {
    if (!hwnd) return;
    if (IsZoomed(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if ((style & (WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZE)) != 0 || (style & WS_POPUP) == 0) {
        style &= ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_MAXIMIZE);
        style |= WS_POPUP;
        SetWindowLongPtrW(hwnd, GWL_STYLE, style);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }
}

void tile_windows_edge_to_edge(ServiceContext& c) noexcept {
    if (!c.host_window || !IsWindow(c.host_window) || c.host_window == c.backdrop_window || c.host_window == c.banner_window) {
        c.host_window = get_effective_game_window();
    }
    if (!c.host_window) return;

    // Save original placement and style if not yet saved
    if (!c.original_placement_saved) {
        GetWindowRect(c.host_window, &c.original_host_rect);
        c.original_host_style = GetWindowLongPtrW(c.host_window, GWL_STYLE);
        c.original_placement_saved = true;
    }

    make_borderless(c.host_window);

    const auto monitors = enumerate_monitors();

    if (c.layout == Layout::multi_monitor && monitors.size() >= 2) {
        // Multi-Monitor Mode: Window 1 fullscreen Monitor 1, Window 2 fullscreen Monitor 2 (Decision 1)
        const auto& m1 = monitors[0];
        const auto& m2 = monitors[1];

        SetWindowPos(
            c.host_window,
            HWND_TOP,
            m1.left,
            m1.top,
            m1.right - m1.left,
            m1.bottom - m1.top,
            SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);

        if (c.child_pid) {
            const HWND guest_hwnd = find_child_process_window(c.child_pid);
            if (guest_hwnd) {
                destroy_loading_banner(c);
                make_borderless(guest_hwnd);
                SetWindowPos(
                    guest_hwnd,
                    HWND_TOP,
                    m2.left,
                    m2.top,
                    m2.right - m2.left,
                    m2.bottom - m2.top,
                    SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            } else {
                ViewportRect vp{0, 0, static_cast<std::uint32_t>(m2.right - m2.left), static_cast<std::uint32_t>(m2.bottom - m2.top)};
                create_loading_banner_window(c, vp, m2.left, m2.top);
            }
        } else if (c.is_spawning.load()) {
            ViewportRect vp{0, 0, static_cast<std::uint32_t>(m2.right - m2.left), static_cast<std::uint32_t>(m2.bottom - m2.top)};
            create_loading_banner_window(c, vp, m2.left, m2.top);
        }
    } else {
        // Single display borderless split (Horizontal or Vertical)
        const HMONITOR monitor = MonitorFromWindow(c.host_window, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(MONITORINFO)};
        if (!GetMonitorInfoW(monitor, &mi)) return;

        const std::uint32_t screen_w = static_cast<std::uint32_t>(mi.rcMonitor.right - mi.rcMonitor.left);
        const std::uint32_t screen_h = static_cast<std::uint32_t>(mi.rcMonitor.bottom - mi.rcMonitor.top);
        if (c.preserve_aspect_ratio) {
            create_backdrop_window(c, mi.rcMonitor);
            if (c.backdrop_window) {
                SetWindowPos(c.backdrop_window, HWND_BOTTOM, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            }
        } else {
            destroy_backdrop_window(c);
        }

        const auto viewports = compute_viewports_2p(screen_w, screen_h, c.layout, c.preserve_aspect_ratio);

        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] tile_windows: Host HWND {} positioned at ({}, {}, {}x{})",
            static_cast<void*>(c.host_window),
            mi.rcMonitor.left + static_cast<int>(viewports[0].x),
            mi.rcMonitor.top + static_cast<int>(viewports[0].y),
            static_cast<int>(viewports[0].width),
            static_cast<int>(viewports[0].height));

        // Position Window 1 (Host)
        SetWindowPos(
            c.host_window,
            HWND_TOP,
            mi.rcMonitor.left + static_cast<int>(viewports[0].x),
            mi.rcMonitor.top + static_cast<int>(viewports[0].y),
            static_cast<int>(viewports[0].width),
            static_cast<int>(viewports[0].height),
            SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);

        // Position Window 2 (Guest) if available, or maintain loading banner
        if (c.child_pid) {
            const HWND guest_hwnd = find_child_process_window(c.child_pid);
            if (guest_hwnd) {
                c.child_window = guest_hwnd;
                destroy_loading_banner(c);
                make_borderless(guest_hwnd);
                SetWindowPos(
                    guest_hwnd,
                    HWND_TOP,
                    mi.rcMonitor.left + static_cast<int>(viewports[1].x),
                    mi.rcMonitor.top + static_cast<int>(viewports[1].y),
                    static_cast<int>(viewports[1].width),
                    static_cast<int>(viewports[1].height),
                    SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            } else {
                create_loading_banner_window(c, viewports[1], mi.rcMonitor.left, mi.rcMonitor.top);
            }
        } else if (c.is_spawning.load()) {
            create_loading_banner_window(c, viewports[1], mi.rcMonitor.left, mi.rcMonitor.top);
        }
    }

    c.windows_tiled = true;
    sync_atomics(c);
}

void restore_host_window(ServiceContext& c) noexcept {
    destroy_backdrop_window(c);
    destroy_loading_banner(c);
    c.child_window = nullptr;
    if (!c.host_window) {
        c.host_window = find_current_process_window();
    }
    if (c.host_window && c.original_placement_saved) {
        if (c.original_host_style != 0) {
            SetWindowLongPtrW(c.host_window, GWL_STYLE, c.original_host_style);
        }
        if (c.original_host_style & WS_MAXIMIZE) {
            ShowWindow(c.host_window, SW_MAXIMIZE);
        } else {
            const int w = c.original_host_rect.right - c.original_host_rect.left;
            const int h = c.original_host_rect.bottom - c.original_host_rect.top;
            SetWindowPos(
                c.host_window,
                HWND_TOP,
                c.original_host_rect.left,
                c.original_host_rect.top,
                w,
                h,
                SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        }

        c.original_placement_saved = false;
    }
    c.windows_tiled = false;
    sync_atomics(c);
}

HWND get_effective_game_window() noexcept {
    const HWND backdrop = g_backdrop_window.load(std::memory_order_relaxed);
    const HWND banner = g_banner_window.load(std::memory_order_relaxed);

    static std::atomic<HWND> s_cached_game_window{nullptr};
    HWND cached = s_cached_game_window.load(std::memory_order_relaxed);
    if (cached && IsWindow(cached) && cached != backdrop && cached != banner) return cached;

    const HWND overlay_wnd = overlay::detail::state().window.load(std::memory_order_relaxed);
    if (overlay_wnd && IsWindow(overlay_wnd) && overlay_wnd != backdrop && overlay_wnd != banner) {
        s_cached_game_window.store(overlay_wnd, std::memory_order_relaxed);
        return overlay_wnd;
    }

    const HWND host = g_host_window.load(std::memory_order_relaxed);
    if (host && IsWindow(host) && host != backdrop && host != banner) {
        s_cached_game_window.store(host, std::memory_order_relaxed);
        return host;
    }

    HWND proc_wnd = find_current_process_window();
    if (proc_wnd && IsWindow(proc_wnd) && proc_wnd != backdrop && proc_wnd != banner) {
        s_cached_game_window.store(proc_wnd, std::memory_order_relaxed);
        return proc_wnd;
    }

    return nullptr;
}

static std::atomic<bool> s_focus_loop_running{false};
static std::thread s_focus_loop_thread;

void start_protoinput_focus_loop() noexcept {
    if (s_focus_loop_running.exchange(true)) return;
    if (s_focus_loop_thread.joinable()) {
        try { s_focus_loop_thread.join(); } catch (...) {}
    }
    s_focus_loop_thread = std::thread([] {
        while (s_focus_loop_running.load(std::memory_order_relaxed)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
            HWND hwnd = get_effective_game_window();
            if (hwnd && IsWindow(hwnd)) {
                if (!original_get_foreground_window || original_get_foreground_window() != hwnd) {
                    PostMessageW(hwnd, WM_ACTIVATE, WA_ACTIVE, 0);
                    PostMessageW(hwnd, WM_ACTIVATEAPP, TRUE, 0);
                    PostMessageW(hwnd, WM_NCACTIVATE, TRUE, 0);
                }
            }
        }
    });
}

void stop_protoinput_focus_loop() noexcept {
    if (!s_focus_loop_running.exchange(false)) return;
    if (s_focus_loop_thread.joinable()) {
        try { s_focus_loop_thread.join(); } catch (...) {}
    }
}

// Detours hook for GetForegroundWindow: returns host or guest HWND when splitscreen is active for all modules (Skate, XInput, Audio, DXGI)
HWND WINAPI hooked_get_foreground_window() {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        HWND cur = get_effective_game_window();
        if (cur) {
            if (is_verbose_logging()) {
                static std::atomic<std::uint64_t> last_fg_log{0};
                const auto now = GetTickCount64();
                if (now - last_fg_log.load(std::memory_order_relaxed) > 3000) {
                    last_fg_log.store(now, std::memory_order_relaxed);
                    void* caller = _ReturnAddress();
                    logging::printf(logging::Level::info, logging::Channel::input,
                        "[Splitscreen] [Verbose] Focus spoofed: GetForegroundWindow returning HWND %p to caller %p",
                        cur, caller);
                }
            }
            return cur;
        }
    }
    if (original_get_foreground_window) {
        return original_get_foreground_window();
    }
    return GetDesktopWindow();
}

// Detours hook for GetActiveWindow: returns host or guest HWND so Frostbite/XInput/Audio never treats instance as inactive
HWND WINAPI hooked_get_active_window() {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        HWND cur = get_effective_game_window();
        if (cur) {
            if (is_verbose_logging()) {
                static std::atomic<std::uint64_t> last_act_log{0};
                const auto now = GetTickCount64();
                if (now - last_act_log.load(std::memory_order_relaxed) > 3000) {
                    last_act_log.store(now, std::memory_order_relaxed);
                    void* caller = _ReturnAddress();
                    logging::printf(logging::Level::info, logging::Channel::input,
                        "[Splitscreen] [Verbose] Focus spoofed: GetActiveWindow returning HWND %p to caller %p",
                        cur, caller);
                }
            }
            return cur;
        }
    }
    if (original_get_active_window) {
        return original_get_active_window();
    }
    return nullptr;
}

// Detours hook for GetFocus: returns host or guest HWND to keep keyboard/gamepad focus active
HWND WINAPI hooked_get_focus() {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        HWND cur = get_effective_game_window();
        if (cur) return cur;
    }
    if (original_get_focus) {
        return original_get_focus();
    }
    return nullptr;
}

// Detours hook for IsIconic: returns FALSE so Frostbite/DXGI/Audio never treats instance as minimized
BOOL WINAPI hooked_is_iconic(HWND hwnd) {
    if (g_unfocused_render_enabled.load(std::memory_order_relaxed)) {
        return FALSE;
    }
    if (original_is_iconic) {
        return original_is_iconic(hwnd);
    }
    return FALSE;
}

// Detours hook for XInputSetState: suppresses rumble bleed to non-assigned pads (Decision 18)
DWORD WINAPI hooked_xinput_set_state(DWORD dwUserIndex, XINPUT_VIBRATION* pVibration) {
    unsigned long physical_slot = dwUserIndex;
    if (!remap_pad_slot(dwUserIndex, physical_slot)) {
        return ERROR_DEVICE_NOT_CONNECTED;
    }
    if (original_xinput_set_state) {
        return original_xinput_set_state(physical_slot, pVibration);
    }
    return ERROR_SUCCESS;
}

// Read PEB ImageBaseAddress from remote 64-bit process
std::uintptr_t get_remote_image_base(HANDLE process) noexcept {
    using PFN_NtQueryInformationProcess = NTSTATUS(NTAPI*)(HANDLE, PROCESSINFOCLASS, PVOID, ULONG, PULONG);
    const auto ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) return 0;
    const auto query = reinterpret_cast<PFN_NtQueryInformationProcess>(
        GetProcAddress(ntdll, "NtQueryInformationProcess"));
    if (!query) return 0;

    PROCESS_BASIC_INFORMATION info{};
    ULONG len = 0;
    if (query(process, ProcessBasicInformation, &info, sizeof(info), &len) != 0 || !info.PebBaseAddress) {
        return 0;
    }

    std::uintptr_t base = 0;
    SIZE_T bytes_read = 0;
    if (!ReadProcessMemory(process, reinterpret_cast<const char*>(info.PebBaseAddress) + 0x10, &base, sizeof(base), &bytes_read) ||
        bytes_read != sizeof(base)) {
        return 0;
    }
    return base;
}

bool is_singleplayer_freeskate() noexcept {
    if (multiplayer_session_active()) {
        return false;
    }
    const auto& challenges = profile_runtime::challenge_runtime();
    if (!challenges.selected.empty()) {
        return false;
    }
    return true;
}

bool detect_system_hdr() noexcept {
    wchar_t env_hdr[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_HDR", env_hdr, 8) > 0) {
        return env_hdr[0] == L'1';
    }
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_HDR", env_hdr, 8) > 0) {
        return env_hdr[0] == L'1';
    }

    const auto ns1 = named_setting_value("RenderDevice.HdrEnable");
    if (ns1.has_value()) {
        if (*ns1 == "1" || *ns1 == "true" || *ns1 == "True") return true;
        if (*ns1 == "0" || *ns1 == "false" || *ns1 == "False") return false;
    }
    const auto ns2 = named_setting_value("Render.HdrEnable");
    if (ns2.has_value()) {
        if (*ns2 == "1" || *ns2 == "true" || *ns2 == "True") return true;
        if (*ns2 == "0" || *ns2 == "false" || *ns2 == "False") return false;
    }

    auto& s = profile_runtime::local_runtime();
    std::uintptr_t manager{}, begin{}, end{}, group0{};
    if (s.base && memory::peek(s.base + addr::local_native_settings::profile_settings_manager, manager) && manager &&
        memory::peek(manager, begin) && memory::peek(manager + 8, end) &&
        begin && end >= begin + 8 && memory::peek(begin, group0) && group0) {
        if (profile_runtime::native_settings().get) {
            auto* val = profile_runtime::native_settings().get(group0, "HDR");
            if (val) {
                auto j = profile_runtime::native_setting_json(val);
                if (j && j->is_boolean()) {
                    return j->get<bool>();
                }
            }
        }
    }

    try {
        std::wstring local_app(32768, L'\0');
        const auto len = GetEnvironmentVariableW(L"LOCALAPPDATA", local_app.data(), 32768);
        if (len > 0) {
            local_app.resize(len);
            const std::filesystem::path host_data = std::filesystem::path(local_app) / L"ReSkate" / L"Game" / L"Skate" / L"data";
            std::error_code ec;
            for (const auto& entry : std::filesystem::recursive_directory_iterator(host_data, ec)) {
                if (entry.is_regular_file() && entry.path().filename() == L"DATA") {
                    std::ifstream df(entry.path(), std::ios::binary);
                    std::vector<char> buffer((std::istreambuf_iterator<char>(df)), std::istreambuf_iterator<char>());
                    for (std::size_t i = 0; i + 5 < buffer.size(); ++i) {
                        if (buffer[i] == 'H' && buffer[i+1] == 'D' && buffer[i+2] == 'R') {
                            if (i >= 1 && static_cast<unsigned char>(buffer[i-1]) == 3) {
                                const unsigned char val = static_cast<unsigned char>(buffer[i+4]);
                                if (val <= 1) return val == 1;
                            }
                        }
                    }
                }
            }
        }
    } catch (...) {}

    return false;
}

// Runtime graphics optimization overrides (Slice 1.8, Decision 56)
void restore_graphics_overrides(ServiceContext& c) noexcept {
    if (!c.graphics_overridden) return;
    for (const auto& [name, val] : c.saved_graphics_settings) {
        const auto res = change_named_setting(name, val, false);
        if (c.verbose_logging) {
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] [Verbose] Graphics restore: {} restored to {} -> {}",
                name, val, res);
        }
    }
    c.saved_graphics_settings.clear();
    c.graphics_overridden = false;
    c.preset_apply_pending = false;
    logging::write(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Graphics settings restored to authored values");
}

void apply_graphics_overrides(ServiceContext& c) noexcept {
    if (!c.optimize_graphics) {
        if (c.graphics_overridden) {
            restore_graphics_overrides(c);
        }
        return;
    }

    struct SettingCandidate {
        const char* name;
        const char* low_val;
        const char* med_val;
        const char* high_val;
        const char* ultra_val;
    };

    static constexpr SettingCandidate candidates[] = {
        {"Render.ResolutionScale", "0.75", "0.85", "1.0", "1.0"},
        {"WorldRender.ShadowsEnable", "0", "1", "1", "1"},
        {"WorldRender.MotionBlurEnable", "0", "0", "1", "1"},
        {"WorldRender.LightTileQuality", "0", "1", "2", "3"},
        {"WorldRender.PlanarReflectionEnable", "0", "0", "1", "1"},
        {"PostProcess.Quality", "0", "1", "2", "3"},
        {"MeshStreaming.PoolSize", "32768", "65536", "131072", "262144"}
    };

    bool any_error = false;
    for (const auto& cand : candidates) {
        const char* target = cand.low_val;
        if (c.graphics_preset == "Medium" || c.graphics_preset == "Balanced") {
            target = cand.med_val;
        } else if (c.graphics_preset == "High" || c.graphics_preset == "Quality") {
            target = cand.high_val;
        } else if (c.graphics_preset == "Ultra" || c.graphics_preset == "Ultra Quality" || c.graphics_preset == "Max") {
            target = cand.ultra_val;
        }

        if (!c.graphics_overridden) {
            const auto cur = named_setting_value(cand.name);
            if (cur.has_value()) {
                c.saved_graphics_settings.push_back({cand.name, *cur});
            }
        }

        const auto res = change_named_setting(cand.name, target, false);
        if (res.starts_with("error: ")) {
            any_error = true;
        } else if (c.verbose_logging) {
            logging::log(logging::Level::info, logging::Channel::runtime,
                "[Splitscreen] [Verbose] Graphics override: {} = {} -> {}",
                cand.name, target, res);
        }
    }

    c.graphics_overridden = true;
    c.preset_apply_pending = any_error;
    if (!any_error) {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Applied graphics optimization preset '{}'",
            c.graphics_preset);
    }
}

void parse_command_line(ServiceContext& c) noexcept {
    wchar_t guest_env[16]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_GUEST", guest_env, 16) > 0 && guest_env[0] == L'1') {
        c.is_guest = true;
        c.enabled = true;
    }
    const wchar_t* cmd = GetCommandLineW();
    if (cmd && wcsstr(cmd, L"-splitscreen-guest") != nullptr) {
        c.is_guest = true;
        c.enabled = true;
    }

    wchar_t env_preset[64]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_PRESET", env_preset, 64) > 0) {
        c.graphics_preset = path_utf8(env_preset);
        c.optimize_graphics = true;
    }
    const wchar_t* preset_arg = cmd ? wcsstr(cmd, L"-splitscreen-preset ") : nullptr;
    if (preset_arg) {
        wchar_t preset_buf[64]{};
        int i = 0;
        const wchar_t* p = preset_arg + 20;
        while (*p && *p != L' ' && i < 63) {
            preset_buf[i++] = *p++;
        }
        c.graphics_preset = path_utf8(preset_buf);
        c.optimize_graphics = true;
    }

    wchar_t env_verb[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_VERBOSE", env_verb, 8) > 0) {
        c.verbose_logging = (env_verb[0] == L'1');
    }
    if (wcsstr(cmd, L"-splitscreen-verbose") != nullptr) {
        c.verbose_logging = true;
    }

    const wchar_t* slot_arg = wcsstr(cmd, L"-slot ");
    if (slot_arg) {
        c.guest_slot = static_cast<std::uint32_t>(_wtoi(slot_arg + 6));
    }

    const wchar_t* pad_arg = wcsstr(cmd, L"-pad-slot ");
    if (pad_arg) {
        c.guest_pad_slot = static_cast<std::uint32_t>(_wtoi(pad_arg + 10));
    }

    if (wcsstr(cmd, L"-loopback") != nullptr) {
        c.loopback_mode = true;
    }

    const wchar_t* layout_arg = wcsstr(cmd, L"-layout ");
    if (layout_arg) {
        wchar_t layout_buf[32]{};
        int i = 0;
        const wchar_t* p = layout_arg + 8;
        while (*p && *p != L' ' && i < 31) {
            layout_buf[i++] = *p++;
        }
        std::string narrow_layout;
        for (const wchar_t ch : layout_buf) {
            if (!ch) break;
            narrow_layout.push_back(static_cast<char>(ch & 0x7f));
        }
        c.layout = parse_layout(narrow_layout);
    }

    wchar_t env_aspect[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_ASPECT", env_aspect, 8) > 0) {
        c.preserve_aspect_ratio = (env_aspect[0] == L'1');
    }
    const wchar_t* aspect_arg = wcsstr(cmd, L"-preserve-aspect ");
    if (aspect_arg) {
        c.preserve_aspect_ratio = (_wtoi(aspect_arg + 17) != 0);
    }

    wchar_t env_audio[32]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_AUDIO", env_audio, 32) > 0) {
        std::string narrow_audio;
        for (const wchar_t ch : env_audio) {
            if (!ch) break;
            narrow_audio.push_back(static_cast<char>(ch & 0x7f));
        }
        c.audio_mode = parse_audio_mode(narrow_audio);
    }
    const wchar_t* audio_arg = wcsstr(cmd, L"-audio-mode ");
    if (audio_arg) {
        wchar_t audio_buf[32]{};
        int i = 0;
        const wchar_t* p = audio_arg + 12;
        while (*p && *p != L' ' && i < 31) {
            audio_buf[i++] = *p++;
        }
        std::string narrow_audio;
        for (const wchar_t ch : audio_buf) {
            if (!ch) break;
            narrow_audio.push_back(static_cast<char>(ch & 0x7f));
        }
        c.audio_mode = parse_audio_mode(narrow_audio);
    }

    wchar_t env_fps[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_FPS", env_fps, 8) > 0) {
        c.show_fps = (env_fps[0] == L'1');
        g_show_fps.store(c.show_fps, std::memory_order_relaxed);
    }
    const wchar_t* fps_arg = cmd ? wcsstr(cmd, L"-splitscreen-fps ") : nullptr;
    if (fps_arg) {
        c.show_fps = (fps_arg[17] == L'1');
        g_show_fps.store(c.show_fps, std::memory_order_relaxed);
    }

    wchar_t env_hdr[8]{};
    if (GetEnvironmentVariableW(L"RESKATE_HDR", env_hdr, 8) > 0) {
        c.hdr_enabled = (env_hdr[0] == L'1');
    }
    if (GetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_HDR", env_hdr, 8) > 0) {
        c.hdr_enabled = (env_hdr[0] == L'1');
    }
    const wchar_t* hdr_arg = cmd ? wcsstr(cmd, L"-splitscreen-hdr ") : nullptr;
    if (hdr_arg) {
        c.hdr_enabled = (hdr_arg[17] == L'1');
    }
}

// Two Frostbite instances each start a job worker per core and the workers spin, so on a shared
// CPU the one that is not the foreground process (which Windows gives longer time slices) is
// starved. Each instance gets its own half of the logical processors instead. Halves are split
// by index, which keeps hyper-thread siblings together.
std::atomic<DWORD_PTR> g_original_affinity{0};

DWORD_PTR half_affinity_mask(DWORD_PTR system_mask, bool upper_half) noexcept {
    std::vector<unsigned> bits;
    for (unsigned i = 0; i < sizeof(DWORD_PTR) * 8; ++i)
        if (system_mask & (DWORD_PTR{1} << i)) bits.push_back(i);
    if (bits.size() < 4) return 0;
    const std::size_t split = bits.size() / 2;
    DWORD_PTR mask = 0;
    for (std::size_t i = upper_half ? split : 0; i < (upper_half ? bits.size() : split); ++i)
        mask |= DWORD_PTR{1} << bits[i];
    return mask;
}

void partition_cpu(bool guest) noexcept {
    DWORD_PTR process_mask = 0, system_mask = 0;
    if (!GetProcessAffinityMask(GetCurrentProcess(), &process_mask, &system_mask)) return;
    DWORD_PTR expected = 0;
    g_original_affinity.compare_exchange_strong(expected, process_mask);
    const DWORD_PTR mask = half_affinity_mask(g_original_affinity.load(), guest);
    if (!mask) return;
    const bool ok = SetProcessAffinityMask(GetCurrentProcess(), mask) != 0;
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] CPU affinity for {}: {:#x} -> {:#x} ({})", guest ? "guest" : "host",
        static_cast<std::uint64_t>(process_mask), static_cast<std::uint64_t>(mask), ok ? "ok" : "failed");
}

void restore_cpu() noexcept {
    const DWORD_PTR original = g_original_affinity.exchange(0);
    if (original) SetProcessAffinityMask(GetCurrentProcess(), original);
}

// Verbose only: game ticks per second and which process Windows really has in front.
void log_tick_rate() noexcept {
    if (!g_verbose_logging.load(std::memory_order_relaxed)) return;
    static unsigned s_ticks = 0;
    static ULONGLONG s_since = 0;
    const auto now = GetTickCount64();
    if (!s_since) s_since = now;
    ++s_ticks;
    if (now - s_since < 5000) return;
    DWORD foreground_pid = 0;
    if (original_get_foreground_window) {
        if (const HWND fg = original_get_foreground_window()) GetWindowThreadProcessId(fg, &foreground_pid);
    }
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] [Verbose] PID {} ({}): {:.1f} ticks/s, real foreground PID {}", GetCurrentProcessId(),
        g_is_guest.load() ? "guest" : "host", s_ticks * 1000.0 / static_cast<double>(now - s_since), foreground_pid);
    s_ticks = 0;
    s_since = now;
}

void apply_guest_strings(std::uintptr_t base) noexcept {
    namespace loc = game::build::v20260929::localization;
    if (!base) return;

    static bool s_strings_applied = false;
    if (s_strings_applied) return;

    const auto matches = [&](std::uintptr_t rva, const auto& prefix) {
        std::array<unsigned char, 19> code{};
        return memory::peek_bytes(base + rva, code.data(), code.size()) &&
               std::memcmp(code.data(), prefix.data(), code.size()) == 0;
    };
    if (!matches(loc::override_store, loc::override_store_prefix) ||
        !matches(loc::override_set, loc::override_set_prefix)) {
        return;
    }

    std::uintptr_t loaded = 0;
    if (!memory::peek(base + loc::database_loaded, loaded) || !loaded) return;
    std::uintptr_t table = 0;
    if (!memory::peek(base + loc::databases, table) || !table) return;
    std::int32_t last = 0;
    if (!memory::peek(base + loc::database_last, last)) return;

    std::uintptr_t database = 0;
    for (std::int32_t i = 0; table && i <= last && i < 64; ++i) {
        std::uint32_t in_use = 0;
        if (!memory::peek(table + 16 * i, in_use)) continue;
        if (in_use) continue;
        std::uintptr_t entry = 0;
        if (!memory::peek(table + 16 * i + 8, entry) || !entry) continue;
        if (memory::peek(entry + 0x10, database) && database) break;
    }
    if (!database) return;

    const auto store_fn = reinterpret_cast<std::uintptr_t (*)()>(base + loc::override_store);
    const auto set_fn = reinterpret_cast<bool (*)(std::uintptr_t, const char*, const char*, int)>(base + loc::override_set);
    const std::uintptr_t store = store_fn();
    if (!store) return;

    constexpr const char* quit_ids[] = {
        "ID_QUIT_GAME",
        "ID_MENU_QUIT",
        "ID_MENU_QUIT_GAME",
        "ID_MENU_QUITGAME",
        "ID_PAUSE_QUIT",
        "ID_PAUSE_QUIT_GAME",
        "ID_PAUSE_QUITGAME",
        "ID_QUIT",
        "ID_UI_PAUSE_QUIT",
        "ID_UI_PAUSE_QUIT_GAME",
        "ID_UI_QUIT_GAME",
        "ID_UI_QUIT",
        "ID_LEAVE_GAME",
        "ID_EXIT_GAME",
        "ID_PAUSE_MENU_QUIT",
        "ID_PAUSE_MENU_QUIT_GAME",
        "ID_OPTIONS_QUIT",
        "ID_COMMON_QUIT",
        "ID_COMMON_QUIT_GAME",
        "ID_GLOBAL_QUIT",
        "ID_GLOBAL_QUIT_GAME",
        "ID_MAINMENU_QUIT",
        "ID_MAINMENU_QUIT_GAME",
        "ID_GENERIC_QUIT"
    };

    unsigned count = 0;
    for (const char* id : quit_ids) {
        if (set_fn(store, id, "Dropout", 0)) {
            ++count;
        }
    }
    s_strings_applied = true;
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Applied guest localization: 'Quit Game' -> 'Dropout' ({} string IDs overridden)", count);
}

} // namespace

void install_focus_hooks() noexcept {
    static std::atomic<bool> s_focus_hooks_installed{false};
    if (s_focus_hooks_installed.load(std::memory_order_relaxed)) return;

    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;

    HookBatch batch;

    void* fg_target = reinterpret_cast<void*>(GetProcAddress(user32, "GetForegroundWindow"));
    if (fg_target && !original_get_foreground_window) {
        const auto prep = hook_prepare(fg_target, reinterpret_cast<void*>(&hooked_get_foreground_window),
            reinterpret_cast<void**>(&original_get_foreground_window));
        if (prep == HookOk) {
            hook_enable(fg_target);
            logging::printf(logging::Level::info, logging::Channel::hooks,
                "[Splitscreen] Hook GetForegroundWindow: success (target=%p, orig=%p)",
                fg_target, original_get_foreground_window);
        } else {
            return; // Detours not initialized yet, will retry on frame tick
        }
    }

    void* act_target = reinterpret_cast<void*>(GetProcAddress(user32, "GetActiveWindow"));
    if (act_target && !original_get_active_window) {
        const auto prep = hook_prepare(act_target, reinterpret_cast<void*>(&hooked_get_active_window),
            reinterpret_cast<void**>(&original_get_active_window));
        if (prep == HookOk) {
            hook_enable(act_target);
            logging::printf(logging::Level::info, logging::Channel::hooks,
                "[Splitscreen] Hook GetActiveWindow: success (target=%p, orig=%p)",
                act_target, original_get_active_window);
        }
    }

    void* focus_target = reinterpret_cast<void*>(GetProcAddress(user32, "GetFocus"));
    if (focus_target && !original_get_focus) {
        const auto prep = hook_prepare(focus_target, reinterpret_cast<void*>(&hooked_get_focus),
            reinterpret_cast<void**>(&original_get_focus));
        if (prep == HookOk) {
            hook_enable(focus_target);
            logging::printf(logging::Level::info, logging::Channel::hooks,
                "[Splitscreen] Hook GetFocus: success (target=%p, orig=%p)",
                focus_target, original_get_focus);
        }
    }

    void* iconic_target = reinterpret_cast<void*>(GetProcAddress(user32, "IsIconic"));
    if (iconic_target && !original_is_iconic) {
        const auto prep = hook_prepare(iconic_target, reinterpret_cast<void*>(&hooked_is_iconic),
            reinterpret_cast<void**>(&original_is_iconic));
        if (prep == HookOk) {
            hook_enable(iconic_target);
            logging::printf(logging::Level::info, logging::Channel::hooks,
                "[Splitscreen] Hook IsIconic: success (target=%p, orig=%p)",
                iconic_target, original_is_iconic);
        }
    }

    for (const auto name : {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"}) {
        HMODULE mod = LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!mod) continue;
        void* target = reinterpret_cast<void*>(GetProcAddress(mod, "XInputSetState"));
        if (target && !original_xinput_set_state) {
            const auto prep = hook_prepare(target, reinterpret_cast<void*>(&hooked_xinput_set_state),
                reinterpret_cast<void**>(&original_xinput_set_state));
            if (prep == HookOk) {
                hook_enable(target);
                logging::printf(logging::Level::info, logging::Channel::hooks,
                    "[Splitscreen] Hook XInputSetState: success (target=%p, orig=%p)",
                    target, original_xinput_set_state);
                break;
            }
        }
    }

    s_focus_hooks_installed.store(true, std::memory_order_relaxed);
}

bool init(std::uintptr_t base) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.initialized) return true;

    c.base = base;
    parse_command_line(c);

    // Disable Windows EcoQoS / Power Throttling for foreground-equivalent background execution
    using PFN_SetProcessInformation = BOOL(WINAPI*)(HANDLE, PROCESS_INFORMATION_CLASS, LPVOID, DWORD);
    if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll")) {
        auto pfn = reinterpret_cast<PFN_SetProcessInformation>(GetProcAddress(k32, "SetProcessInformation"));
        if (pfn) {
            PROCESS_POWER_THROTTLING_STATE throttling{};
            throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
            throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION;
            throttling.StateMask = 0;
            pfn(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling));
        }
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    if (c.is_guest) partition_cpu(true);

    // If host process, set up Win32 Job Object for clean process containment (Decision 39)
    if (!c.is_guest) {
        c.job_object = create_child_job_object();
    }

    // Initialize IPC shared memory block (Slice 1.8 refinement, Decision 56)
    if (!c.is_guest) {
        c.ipc_file = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SplitscreenIPCState), L"Local\\ReSkateSplitscreenIPC");
        if (c.ipc_file) {
            c.ipc_state = reinterpret_cast<SplitscreenIPCState*>(MapViewOfFile(c.ipc_file, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SplitscreenIPCState)));
            if (c.ipc_state) {
                c.ipc_state->magic = 0x53504C54;
                c.ipc_state->version = 1;
                c.ipc_state->sequence = 1;
                strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
                c.ipc_state->optimize_graphics = c.optimize_graphics;
                c.ipc_state->hdr_enabled = is_hdr_enabled();
                c.ipc_state->show_fps = c.show_fps;
            }
        }
    } else {
        c.ipc_file = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, L"Local\\ReSkateSplitscreenIPC");
        if (!c.ipc_file) {
            c.ipc_file = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SplitscreenIPCState), L"Local\\ReSkateSplitscreenIPC");
        }
        if (c.ipc_file) {
            c.ipc_state = reinterpret_cast<SplitscreenIPCState*>(MapViewOfFile(c.ipc_file, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SplitscreenIPCState)));
        }
    }

    install_focus_hooks();

    c.initialized = true;
    sync_atomics(c);

    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Initialized multi-instance splitscreen service (role: {}, slot: {}, pad: {}, layout: {}, verbose: {})",
        c.is_guest ? "Guest" : "Host", c.guest_slot, c.is_guest ? c.guest_pad_slot : c.p1_pad, layout_name(c.layout),
        c.verbose_logging ? "true" : "false");
    logging::log(logging::Level::info, logging::Channel::input,
        "[Splitscreen] Instance {}: Mapping virtual pad 0 -> physical pad {}",
        c.is_guest ? 2 : 1, c.is_guest ? c.guest_pad_slot : c.p1_pad);
    if (c.verbose_logging) {
        const wchar_t* cmd_dbg = GetCommandLineW();
        std::string cmd_str = cmd_dbg ? path_utf8(cmd_dbg) : std::string("null");
        log_verbose("[Splitscreen] [Verbose] Initialized with command line: {}", cmd_str);
    }

    return true;
}

void tick([[maybe_unused]] std::uintptr_t base, [[maybe_unused]] std::uintptr_t client, [[maybe_unused]] bool ready) noexcept {
    if (!original_get_foreground_window) {
        install_focus_hooks();
    }
    bool should_spawn_p2 = false;
    bool do_restore_host = false;
    bool do_tile_windows = false;
    HWND guest_retile_wnd = nullptr;
    RECT guest_target_r{};
    HWND snap_child_wnd = nullptr;
    HWND snap_host_wnd = nullptr;
    RECT snap_child_rect{};
    RECT snap_host_rect{};

    {
        auto& c = ctx();
        std::lock_guard lock(c.mutex);
        if (!c.initialized) return;

        ++c.tick_count;

        // Guest process operation
        if (c.is_guest) {
            apply_guest_strings(base);
            const HWND my_wnd = find_current_process_window();
            if (my_wnd) {
                RECT target_r{};
                const auto monitors = enumerate_monitors();
                if (c.layout == Layout::multi_monitor && monitors.size() >= 2) {
                    const auto& m2 = monitors[1];
                    target_r = { m2.left, m2.top, m2.right, m2.bottom };
                } else {
                    const HMONITOR mon = MonitorFromWindow(my_wnd, MONITOR_DEFAULTTOPRIMARY);
                    MONITORINFO mi{sizeof(MONITORINFO)};
                    if (GetMonitorInfoW(mon, &mi)) {
                        const std::uint32_t screen_w = static_cast<std::uint32_t>(mi.rcMonitor.right - mi.rcMonitor.left);
                        const std::uint32_t screen_h = static_cast<std::uint32_t>(mi.rcMonitor.bottom - mi.rcMonitor.top);
                        const auto viewports = compute_viewports_2p(screen_w, screen_h, c.layout, c.preserve_aspect_ratio);
                        target_r.left = mi.rcMonitor.left + static_cast<int>(viewports[1].x);
                        target_r.top = mi.rcMonitor.top + static_cast<int>(viewports[1].y);
                        target_r.right = target_r.left + static_cast<int>(viewports[1].width);
                        target_r.bottom = target_r.top + static_cast<int>(viewports[1].height);
                    }
                }

                if (target_r.right > target_r.left) {
                    RECT cur{};
                    GetWindowRect(my_wnd, &cur);
                    if (!c.windows_tiled || (c.tick_count % 15 == 0)) {
                        if (!c.windows_tiled ||
                            std::abs(cur.left - target_r.left) > 2 ||
                            std::abs(cur.top - target_r.top) > 2 ||
                            std::abs((cur.right - cur.left) - (target_r.right - target_r.left)) > 2 ||
                            std::abs((cur.bottom - cur.top) - (target_r.bottom - target_r.top)) > 2)
                        {
                            guest_retile_wnd = my_wnd;
                            guest_target_r = target_r;
                            c.windows_tiled = true;
                            sync_atomics(c);
                        }
                    }
                }
            }
            // Check IPC state from Host
            if (c.ipc_state && c.ipc_state->magic == 0x53504C54) {
                if (c.ipc_state->sequence != c.last_ipc_sequence) {
                    c.last_ipc_sequence = c.ipc_state->sequence;
                    c.graphics_preset = c.ipc_state->graphics_preset;
                    c.optimize_graphics = c.ipc_state->optimize_graphics;
                    c.hdr_enabled = c.ipc_state->hdr_enabled;
                    c.show_fps = c.ipc_state->show_fps;
                    g_show_fps.store(c.show_fps, std::memory_order_relaxed);
                    c.pending_preset_update.store(true, std::memory_order_relaxed);
                    c.pending_fps_update.store(true, std::memory_order_relaxed);
                }
            }
            if (c.pending_preset_update.exchange(false) || c.preset_apply_pending) {
                if (c.optimize_graphics) {
                    apply_graphics_overrides(c);
                } else if (c.graphics_overridden) {
                    restore_graphics_overrides(c);
                }
            }
            if (c.pending_fps_update.exchange(false)) {
                (void)change_named_setting("Render.DrawFrameRate", c.show_fps ? "1" : "0", false);
                (void)change_named_setting("Render.DrawFps", c.show_fps ? "1" : "0", false);
            }
        } else {
            // Host process operation:
            if (c.pending_preset_update.exchange(false) || c.preset_apply_pending) {
                if ((c.child_pid != 0 || c.child_process) && c.optimize_graphics) {
                    apply_graphics_overrides(c);
                } else if (c.graphics_overridden) {
                    restore_graphics_overrides(c);
                }
            }
            if (c.pending_fps_update.exchange(false)) {
                (void)change_named_setting("Render.DrawFrameRate", c.show_fps ? "1" : "0", false);
                (void)change_named_setting("Render.DrawFps", c.show_fps ? "1" : "0", false);
            }
            if (c.pending_restore_host.exchange(false)) {
                do_restore_host = true;
            }
            if (c.pending_tile_windows.exchange(false)) {
                do_tile_windows = true;
            }
            // 0. Pump message queue for loading placeholder and backdrop windows if active on this thread
            if (c.banner_window && IsWindow(c.banner_window)) {
                MSG msg;
                while (PeekMessageW(&msg, c.banner_window, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }
            if (c.backdrop_window && IsWindow(c.backdrop_window)) {
                MSG msg;
                while (PeekMessageW(&msg, c.backdrop_window, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
            }

            // 1. Check if child process is still alive
            if (c.child_process) {
                DWORD exit_code = 0;
                if (GetExitCodeProcess(c.child_process, &exit_code) && exit_code != STILL_ACTIVE) {
                    logging::log(logging::Level::info, logging::Channel::runtime,
                        "[Splitscreen] Child process (PID {}) terminated with code {:#x}", c.child_pid, exit_code);
                    CloseHandle(c.child_process);
                    if (c.child_thread) CloseHandle(c.child_thread);
                    c.child_process = nullptr;
                    c.child_thread = nullptr;
                    c.child_pid = 0;
                    c.child_window = nullptr;
                    c.is_spawning.store(false);
                    c.join_prompt.reset();
                    c.windows_tiled = false;
                    sync_atomics(c);
                    do_restore_host = true;
                } else if (c.windows_tiled && (c.tick_count % 15 == 0)) {
                    // Verify child and host window rects periodically to snap back if Frostbite resize occurred
                    const auto monitors = enumerate_monitors();
                    RECT expected_p1{};
                    RECT expected_p2{};
                    if (c.layout == Layout::multi_monitor && monitors.size() >= 2) {
                        const auto& m1 = monitors[0];
                        const auto& m2 = monitors[1];
                        expected_p1 = { m1.left, m1.top, m1.right, m1.bottom };
                        expected_p2 = { m2.left, m2.top, m2.right, m2.bottom };
                    } else if (c.host_window && IsWindow(c.host_window)) {
                        const HMONITOR monitor = MonitorFromWindow(c.host_window, MONITOR_DEFAULTTOPRIMARY);
                        MONITORINFO mi{sizeof(MONITORINFO)};
                        if (GetMonitorInfoW(monitor, &mi)) {
                            const std::uint32_t screen_w = static_cast<std::uint32_t>(mi.rcMonitor.right - mi.rcMonitor.left);
                            const std::uint32_t screen_h = static_cast<std::uint32_t>(mi.rcMonitor.bottom - mi.rcMonitor.top);
                            const auto viewports = compute_viewports_2p(screen_w, screen_h, c.layout, c.preserve_aspect_ratio);
                            expected_p1.left = mi.rcMonitor.left + static_cast<int>(viewports[0].x);
                            expected_p1.top = mi.rcMonitor.top + static_cast<int>(viewports[0].y);
                            expected_p1.right = expected_p1.left + static_cast<int>(viewports[0].width);
                            expected_p1.bottom = expected_p1.top + static_cast<int>(viewports[0].height);

                            expected_p2.left = mi.rcMonitor.left + static_cast<int>(viewports[1].x);
                            expected_p2.top = mi.rcMonitor.top + static_cast<int>(viewports[1].y);
                            expected_p2.right = expected_p2.left + static_cast<int>(viewports[1].width);
                            expected_p2.bottom = expected_p2.top + static_cast<int>(viewports[1].height);
                        }
                    }

                    if (c.child_window && IsWindow(c.child_window) && (expected_p2.right > expected_p2.left)) {
                        RECT cur_child{};
                        GetWindowRect(c.child_window, &cur_child);
                        if (std::abs(cur_child.left - expected_p2.left) > 2 ||
                            std::abs(cur_child.top - expected_p2.top) > 2 ||
                            std::abs((cur_child.right - cur_child.left) - (expected_p2.right - expected_p2.left)) > 2 ||
                            std::abs((cur_child.bottom - cur_child.top) - (expected_p2.bottom - expected_p2.top)) > 2)
                        {
                            snap_child_wnd = c.child_window;
                            snap_child_rect = expected_p2;
                        }
                    }
                    if (c.host_window && IsWindow(c.host_window) && (expected_p1.right > expected_p1.left)) {
                        RECT cur_host{};
                        GetWindowRect(c.host_window, &cur_host);
                        if (std::abs(cur_host.left - expected_p1.left) > 2 ||
                            std::abs(cur_host.top - expected_p1.top) > 2 ||
                            std::abs((cur_host.right - cur_host.left) - (expected_p1.right - expected_p1.left)) > 2 ||
                            std::abs((cur_host.bottom - cur_host.top) - (expected_p1.bottom - expected_p1.top)) > 2)
                        {
                            snap_host_wnd = c.host_window;
                            snap_host_rect = expected_p1;
                        }
                    }
                }
            }

            // 2. Two-Step "Press START to Join" trigger (Slice 1.7, Decision 55)
            if (c.enabled && !c.child_process && !c.is_spawning.load() && ready) {
                const auto xinput_fn = get_xinput_fn();
                if (xinput_fn) {
                    const auto now_ms = current_time_ms();

                    // Check timeout (5s confirm window)
                    const auto timeout_evt = c.join_prompt.check_timeout(now_ms);
                    if (timeout_evt == JoinPromptEvent::timeout && c.verbose_logging) {
                        logging::log(logging::Level::info, logging::Channel::runtime,
                            "[Splitscreen] [Verbose] Join prompt timed out - reset to idle");
                    }

                    const bool singleplayer_ok = is_singleplayer_freeskate();

                    for (std::uint32_t slot = 0; slot < 4; ++slot) {
                        if (slot == c.p1_pad) continue; // Skip Player 1's pad
                        XINPUT_STATE state{};
                        DWORD res = ERROR_DEVICE_NOT_CONNECTED;
                        {
                            overlay::detail::OverlayInputAccess access;
                            res = xinput_fn(slot, &state);
                        }
                        const bool connected = (res == ERROR_SUCCESS);
                        if (c.verbose_logging && (c.tick_count % 300 == 0)) {
                            logging::log(logging::Level::info, logging::Channel::runtime,
                                "[Splitscreen] [Verbose] START scan: P1 pad={}, checking Pad {} (connected={}, buttons={:#x})",
                                c.p1_pad, slot, connected, connected ? state.Gamepad.wButtons : 0);
                        }

                        const auto evt = c.join_prompt.update_slot(
                            slot,
                            connected,
                            connected ? state.Gamepad.wButtons : static_cast<std::uint16_t>(0),
                            now_ms,
                            singleplayer_ok);

                        switch (evt) {
                            case JoinPromptEvent::blocked_by_guard: {
                                overlay::notify(overlay::NoticeLevel::warning, "Splitscreen",
                                    "Splitscreen can only be initiated in singleplayer freeskate.");
                                logging::log(logging::Level::info, logging::Channel::runtime,
                                    "[Splitscreen] START pressed on physical Pad {} blocked: singleplayer freeskate guard active", slot);
                                break;
                            }
                            case JoinPromptEvent::prompt_arm: {
                                overlay::notify(overlay::NoticeLevel::info, "Splitscreen",
                                    "Player 2: press START again to join");
                                logging::log(logging::Level::info, logging::Channel::runtime,
                                    "[Splitscreen] START pressed on physical Pad {} - armed confirm window: 'Player 2: press START again to join'", slot);
                                break;
                            }
                            case JoinPromptEvent::confirmed: {
                                c.p2_pad = slot;
                                sync_atomics(c);
                                logging::log(logging::Level::info, logging::Channel::runtime,
                                    "[Splitscreen] Second START confirmed on physical Pad {} - auto-spawning Player 2", slot);
                                should_spawn_p2 = true;
                                break;
                            }
                            case JoinPromptEvent::cancelled: {
                                if (c.verbose_logging) {
                                    logging::log(logging::Level::info, logging::Channel::runtime,
                                        "[Splitscreen] [Verbose] Join prompt cancelled on Pad {} - reset to idle", slot);
                                }
                                break;
                            }
                            case JoinPromptEvent::timeout: {
                                if (c.verbose_logging) {
                                    logging::log(logging::Level::info, logging::Channel::runtime,
                                        "[Splitscreen] [Verbose] Join prompt timed out on Pad {} - reset to idle", slot);
                                }
                                break;
                            }
                            case JoinPromptEvent::none:
                            default:
                                break;
                        }

                        if (should_spawn_p2) {
                            break;
                        }
                    }
                }
            } else {
                c.join_prompt.reset();
            }
        }
    } // End of c.mutex lock

    if (guest_retile_wnd) {
        make_borderless(guest_retile_wnd);
        SetWindowPos(guest_retile_wnd, HWND_TOP,
            guest_target_r.left,
            guest_target_r.top,
            guest_target_r.right - guest_target_r.left,
            guest_target_r.bottom - guest_target_r.top,
            SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return;
    }

    if (do_restore_host) {
        auto& c = ctx();
        restore_cpu();
        destroy_backdrop_window(c);
        destroy_loading_banner(c);
        restore_graphics_overrides(c);
        restore_host_window(c);
    }
    if (do_tile_windows) {
        auto& c = ctx();
        tile_windows_edge_to_edge(c);
    }
    if (snap_child_wnd) {
        make_borderless(snap_child_wnd);
        SetWindowPos(snap_child_wnd, HWND_TOP,
            snap_child_rect.left, snap_child_rect.top,
            snap_child_rect.right - snap_child_rect.left,
            snap_child_rect.bottom - snap_child_rect.top,
            SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    if (snap_host_wnd) {
        make_borderless(snap_host_wnd);
        SetWindowPos(snap_host_wnd, HWND_TOP,
            snap_host_rect.left, snap_host_rect.top,
            snap_host_rect.right - snap_host_rect.left,
            snap_host_rect.bottom - snap_host_rect.top,
            SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    if (should_spawn_p2) {
        spawn_p2();
    }

    log_tick_rate();
}

bool is_enabled() noexcept {
    return g_unfocused_render_enabled.load(std::memory_order_relaxed);
}

void set_enabled(bool enabled) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    c.enabled = enabled;
    sync_atomics(c);
    if (!enabled && c.child_process) {
        despawn_p2();
    }
}

bool is_verbose_logging() noexcept {
    return g_verbose_logging.load(std::memory_order_relaxed);
}

void set_verbose_logging(bool enabled) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    c.verbose_logging = enabled;
    g_verbose_logging.store(enabled, std::memory_order_relaxed);
    SetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_VERBOSE", enabled ? L"1" : L"0");
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Verbose diagnostic logging {}", enabled ? "ENABLED" : "DISABLED");
}

Layout get_layout() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.layout;
}

void set_layout(Layout layout) noexcept {
    auto& c = ctx();
    bool should_tile = false;
    {
        std::lock_guard lock(c.mutex);
        if (c.layout == layout) return;
        c.layout = layout;
        if (c.is_guest) {
            c.windows_tiled = false;
        } else if (c.child_process || c.windows_tiled || c.is_spawning.load()) {
            should_tile = true;
        }
    }
    if (should_tile) {
        tile_windows_edge_to_edge(c);
    }
}

bool is_preserve_aspect_ratio() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.preserve_aspect_ratio;
}

void set_preserve_aspect_ratio(bool preserve) noexcept {
    auto& c = ctx();
    bool should_tile = false;
    {
        std::lock_guard lock(c.mutex);
        if (c.preserve_aspect_ratio == preserve) return;
        c.preserve_aspect_ratio = preserve;
        SetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_ASPECT", preserve ? L"1" : L"0");
        if (c.is_guest) {
            c.windows_tiled = false;
        } else if (c.child_process || c.windows_tiled || c.is_spawning.load()) {
            should_tile = true;
        }
    }
    if (should_tile) {
        tile_windows_edge_to_edge(c);
    }
}

AudioMode get_audio_mode() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.audio_mode;
}

void set_audio_mode(AudioMode mode) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.audio_mode == mode) return;
    c.audio_mode = mode;
    const auto name = audio_mode_name(mode);
    const std::wstring wide_name(name.begin(), name.end());
    SetEnvironmentVariableW(L"RESKATE_SPLITSCREEN_AUDIO", wide_name.c_str());
    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] Audio mode changed to {}", name);
}

std::size_t monitor_count() noexcept {
    return enumerate_monitors().size();
}

bool is_guest() noexcept {
    return g_is_guest.load(std::memory_order_relaxed);
}

std::uint32_t guest_slot() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.guest_slot;
}

bool is_unfocused_render_enabled() noexcept {
    return g_unfocused_render_enabled.load(std::memory_order_relaxed);
}

bool is_pad_active() noexcept {
    return g_pad_active.load(std::memory_order_relaxed);
}

void dropout() noexcept {
    if (g_is_guest.load(std::memory_order_relaxed)) {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] Guest requested dropout. Exiting secondary instance.");
        ExitProcess(0);
    } else {
        despawn_p2();
    }
}

bool is_pad_connected(std::uint32_t pad_slot) noexcept {
    if (pad_slot > 3) return false;
    const auto fn = get_xinput_fn();
    if (!fn) return false;
    XINPUT_STATE state{};
    overlay::detail::OverlayInputAccess access;
    return fn(pad_slot, &state) == ERROR_SUCCESS;
}

bool remap_pad_slot(unsigned long query_slot, unsigned long& physical_slot) noexcept {
    std::uint32_t out_pad = 0;
    const bool connected = remap_pad_slot_logic(
        g_is_guest.load(std::memory_order_relaxed),
        g_pad_active.load(std::memory_order_relaxed),
        query_slot,
        g_p1_pad.load(std::memory_order_relaxed),
        g_guest_pad.load(std::memory_order_relaxed),
        out_pad);
    if (connected) {
        physical_slot = out_pad;
        return true;
    }
    return false;
}

unsigned long query_raw_xinput(unsigned long slot, void* state) noexcept {
    const auto fn = get_xinput_fn();
    if (!fn) return ERROR_DEVICE_NOT_CONNECTED;
    return fn(slot, static_cast<XINPUT_STATE*>(state));
}

void log_xinput_poll(const char* src, unsigned long query_slot, unsigned long physical_slot, unsigned long result, const void* state_ptr) noexcept {
    auto& c = ctx();
    if (!c.verbose_logging) return;
    const auto* state = static_cast<const XINPUT_STATE*>(state_ptr);
    const unsigned long packet = (result == ERROR_SUCCESS && state) ? state->dwPacketNumber : 0;
    const unsigned short buttons = (result == ERROR_SUCCESS && state) ? state->Gamepad.wButtons : 0;
    const short lx = (result == ERROR_SUCCESS && state) ? state->Gamepad.sThumbLX : 0;
    const short ly = (result == ERROR_SUCCESS && state) ? state->Gamepad.sThumbLY : 0;
    const short rx = (result == ERROR_SUCCESS && state) ? state->Gamepad.sThumbRX : 0;
    const short ry = (result == ERROR_SUCCESS && state) ? state->Gamepad.sThumbRY : 0;
    const bool sticks_active = std::abs(int{lx}) > 8000 || std::abs(int{ly}) > 8000 ||
                               std::abs(int{rx}) > 8000 || std::abs(int{ry}) > 8000;

    static std::atomic<std::uint64_t> last_log_tick{0};
    static std::atomic<unsigned short> last_logged_buttons{0};
    const auto now = GetTickCount64();
    const bool changed = (buttons != last_logged_buttons.exchange(buttons));
    if (changed || sticks_active || (now - last_log_tick.load(std::memory_order_relaxed) > 3000)) {
        last_log_tick.store(now, std::memory_order_relaxed);
        try {
            logging::log(logging::Level::info, logging::Channel::input,
                "[Splitscreen] [Verbose] XInput poll (PID {}, src={}): virtual {} -> physical {}, res={}, packet={}, buttons={:#06x}, L=({}, {}), R=({}, {})",
                GetCurrentProcessId(), src ? src : "unknown", query_slot, physical_slot, result, packet, buttons, lx, ly, rx, ry);
        } catch (...) {}
    }
}

bool is_p2_spawned() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return true;
    if (c.is_spawning.load()) return true;
    if (!c.child_process) return false;
    DWORD exit_code = 0;
    return GetExitCodeProcess(c.child_process, &exit_code) && (exit_code == STILL_ACTIVE);
}

// Builds an environment block for the guest process inheriting the parent environment
// but overriding splitscreen-specific settings (resolution, forced windowed, offline steam)
std::vector<wchar_t> create_guest_environment_block(std::uint32_t width, std::uint32_t height, std::uint32_t p2_pad, const std::wstring& wide_layout, bool verbose, bool preserve_aspect, const std::wstring& wide_audio, bool mute_guest, const std::wstring& wide_preset, bool show_fps, bool hdr_enabled) {
    LPWCH env_strings = GetEnvironmentStringsW();
    if (!env_strings) return {};

    std::map<std::wstring, std::wstring> env_map;
    const wchar_t* cur = env_strings;
    while (*cur) {
        std::wstring entry(cur);
        cur += entry.size() + 1;
        const auto eq = entry.find(L'=');
        if (eq != std::wstring::npos && eq > 0) {
            env_map[entry.substr(0, eq)] = entry.substr(eq + 1);
        }
    }
    FreeEnvironmentStringsW(env_strings);

    env_map[L"RESKATE_SPLITSCREEN_GUEST"] = L"1";
    env_map[L"RESKATE_SPLITSCREEN_SLOT"] = L"1";
    env_map[L"RESKATE_SPLITSCREEN_PAD"] = std::to_wstring(p2_pad);
    env_map[L"RESKATE_SPLITSCREEN_LAYOUT"] = wide_layout;
    env_map[L"RESKATE_SPLITSCREEN_AUDIO"] = wide_audio;
    if (mute_guest) {
        env_map[L"RESKATE_MUTE"] = L"1";
    }
    if (!wide_preset.empty()) {
        env_map[L"RESKATE_SPLITSCREEN_PRESET"] = wide_preset;
    }
    env_map[L"RESKATE_SPLITSCREEN_FPS"] = show_fps ? L"1" : L"0";
    env_map[L"RESKATE_SPLITSCREEN_HDR"] = hdr_enabled ? L"1" : L"0";
    env_map[L"RESKATE_HDR"] = hdr_enabled ? L"1" : L"0";
    env_map[L"RESKATE_OFFLINE"] = L"1";
    env_map[L"RESKATE_OFFLINE_STEAM_ID"] = L"76561197960265730";
    env_map[L"RESKATE_FORCE_WINDOWED"] = L"1";
    env_map[L"RESKATE_WINDOW_WIDTH"] = std::to_wstring(width);
    env_map[L"RESKATE_WINDOW_HEIGHT"] = std::to_wstring(height);
    env_map[L"RESKATE_SPLITSCREEN_VERBOSE"] = verbose ? L"1" : L"0";
    env_map[L"RESKATE_SPLITSCREEN_ASPECT"] = preserve_aspect ? L"1" : L"0";

    std::vector<wchar_t> buffer;
    for (const auto& [k, v] : env_map) {
        const std::wstring line = k + L"=" + v;
        buffer.insert(buffer.end(), line.begin(), line.end());
        buffer.push_back(L'\0');
    }
    buffer.push_back(L'\0');
    return buffer;
}



void spawn_p2() noexcept {
    auto& c = ctx();
    std::wstring exe_path_str;
    std::wstring wide_layout;
    std::wstring wide_audio;
    std::wstring wide_preset;
    bool opt_graphics = false;
    bool mute_guest = false;
    std::uint32_t p2_pad = 1;
    HANDLE job = nullptr;
    std::uint32_t p2_w = 960;
    std::uint32_t p2_h = 1080;
    bool verbose = false;
    bool preserve = true;
    bool show_fps = false;
    bool hdr_enabled = false;
    {
        std::lock_guard lock(c.mutex);
        if (c.is_guest || c.child_process || c.is_spawning.load()) return;

        if (!is_singleplayer_freeskate()) {
            overlay::notify(overlay::NoticeLevel::warning, "Splitscreen",
                "Splitscreen can only be initiated in singleplayer freeskate.");
            return;
        }

        c.is_spawning.store(true);
        sync_atomics(c);

        // Resolve current executable path (Skate.exe)
        std::array<wchar_t, MAX_PATH> exe_path{};
        if (GetModuleFileNameW(nullptr, exe_path.data(), static_cast<DWORD>(exe_path.size())) == 0) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: Failed to determine executable path");
            c.is_spawning.store(false);
            c.pending_restore_host.store(true);
            sync_atomics(c);
            return;
        }
        exe_path_str = exe_path.data();

        const auto lay_str = layout_name(c.layout);
        wide_layout = std::wstring(lay_str.begin(), lay_str.end());
        const auto audio_str = audio_mode_name(c.audio_mode);
        wide_audio = std::wstring(audio_str.begin(), audio_str.end());
        mute_guest = (c.audio_mode == AudioMode::mute_guest);
        p2_pad = c.p2_pad;
        job = c.job_object;

        opt_graphics = c.optimize_graphics;
        const auto preset_str = c.graphics_preset;
        wide_preset = std::wstring(preset_str.begin(), preset_str.end());
        show_fps = c.show_fps;
        hdr_enabled = is_hdr_enabled();
        c.hdr_enabled = hdr_enabled;

        if (c.ipc_state) {
            strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
            c.ipc_state->optimize_graphics = opt_graphics;
            c.ipc_state->hdr_enabled = hdr_enabled;
            c.ipc_state->show_fps = show_fps;
            ++c.ipc_state->sequence;
        }

        const HMONITOR monitor = MonitorFromWindow(c.host_window ? c.host_window : get_effective_game_window(), MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{sizeof(MONITORINFO)};
        if (!GetMonitorInfoW(monitor, &mi)) {
            mi.rcMonitor.left = 0; mi.rcMonitor.top = 0; mi.rcMonitor.right = 1920; mi.rcMonitor.bottom = 1080;
        }
        const std::uint32_t screen_w = static_cast<std::uint32_t>(mi.rcMonitor.right - mi.rcMonitor.left);
        const std::uint32_t screen_h = static_cast<std::uint32_t>(mi.rcMonitor.bottom - mi.rcMonitor.top);
        const auto viewports = compute_viewports_2p(screen_w, screen_h, c.layout, c.preserve_aspect_ratio);
        p2_w = viewports[1].width;
        p2_h = viewports[1].height;

        verbose = c.verbose_logging;
        preserve = c.preserve_aspect_ratio;
    }

    // Queue graphics runtime override and FPS counter updates on the game update thread
    c.pending_preset_update.store(true, std::memory_order_relaxed);
    c.pending_fps_update.store(true, std::memory_order_relaxed);

    // Immediately tile Host Window 1 and display loading banner on Viewport 2 OUTSIDE c.mutex!
    partition_cpu(false);
    tile_windows_edge_to_edge(c);

    logging::log(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] spawn_p2: Initiating Player 2 launch. Layout={}, P2 dimensions={}x{}, P2 physical pad={}, OptGraphics={}, HDR={}",
        path_utf8(wide_layout), p2_w, p2_h, p2_pad, opt_graphics ? path_utf8(wide_preset) : "Disabled", hdr_enabled ? "Enabled" : "Disabled");

    // Launch secondary instance and remote injection asynchronously to prevent freezing host frame loop
    std::thread([exe_path_str, wide_layout, wide_audio, wide_preset, opt_graphics, mute_guest, p2_pad, p2_w, p2_h, job, verbose, preserve, show_fps, hdr_enabled]() {
        std::wstring cmd_args = std::format(
            L"\"{}\" -splitscreen-guest -slot 1 -pad-slot {} -layout {} -preserve-aspect {} -audio-mode {}"
            L" -Window.Width {} -Window.Height {} -Window.AutoSize 0 -Window.FullscreenAutoSize 0"
            L" -RenderDevice.FullscreenModeEnable 0 -RenderDevice.WindowedBorderless 0",
            exe_path_str, p2_pad, wide_layout, preserve ? 1 : 0, wide_audio, p2_w, p2_h);
        if (mute_guest) {
            cmd_args += L" -Audio.Mute 1 -AudioDevice.AudioVolume 0";
        }
        if (opt_graphics && !wide_preset.empty()) {
            cmd_args += std::format(L" -splitscreen-preset {}", wide_preset);
        }
        if (show_fps) {
            cmd_args += L" -splitscreen-fps 1";
        }
        if (hdr_enabled) {
            cmd_args += L" -splitscreen-hdr 1 -RenderDevice.HdrEnable 1 -Render.HdrEnable 1";
        } else {
            cmd_args += L" -splitscreen-hdr 0 -RenderDevice.HdrEnable 0 -Render.HdrEnable 0";
        }
        if (verbose) {
            cmd_args += L" -splitscreen-verbose";
        }

        std::vector<wchar_t> cmd_buffer(cmd_args.begin(), cmd_args.end());
        cmd_buffer.push_back(L'\0');

        auto env_block = create_guest_environment_block(p2_w, p2_h, p2_pad, wide_layout, verbose, preserve, wide_audio, mute_guest, opt_graphics ? wide_preset : L"", show_fps, hdr_enabled);
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] spawn_p2: Creating secondary process: {}", path_utf8(cmd_args));
        const auto working_dir = std::filesystem::path(exe_path_str).parent_path().wstring();

        STARTUPINFOW si{sizeof(STARTUPINFOW)};
        PROCESS_INFORMATION pi{};

        const BOOL created = CreateProcessW(
            nullptr,
            cmd_buffer.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT,
            env_block.empty() ? nullptr : env_block.data(),
            working_dir.c_str(),
            &si,
            &pi);

        if (!created) {
            logging::log(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: CreateProcessW failed (error {:#x})", GetLastError());
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        if (job) {
            if (!AssignProcessToJobObject(job, pi.hProcess)) {
                logging::log(logging::Level::warning, logging::Channel::runtime,
                    "[Splitscreen] spawn_p2: AssignProcessToJobObject failed (error {:#x})", GetLastError());
            }
        }

        const auto image_base = get_remote_image_base(pi.hProcess);
        if (!image_base) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: Failed to determine child process image base");
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        launcher::LoaderGate loader_gate;
        try {
            loader_gate = launcher::prepare_loader_for_injection(
                pi.hProcess, pi.hThread, pi.dwProcessId, image_base);
        } catch (const std::exception& e) {
            logging::log(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: prepare_loader_for_injection failed: {}", e.what());
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        HMODULE h_self = nullptr;
        if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
            reinterpret_cast<LPCWSTR>(&init), &h_self)) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: Failed to get current module handle");
            loader_gate.resume();
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        wchar_t dll_path[MAX_PATH]{};
        if (GetModuleFileNameW(h_self, dll_path, MAX_PATH) == 0) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: Failed to get ReSkate.dll path");
            loader_gate.resume();
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        const auto byte_count = (wcslen(dll_path) + 1) * sizeof(wchar_t);
        void* remote_path = VirtualAllocEx(pi.hProcess, nullptr, byte_count, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!remote_path || !WriteProcessMemory(pi.hProcess, remote_path, dll_path, byte_count, nullptr)) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: Failed to allocate/write DLL path in remote process");
            if (remote_path) VirtualFreeEx(pi.hProcess, remote_path, 0, MEM_RELEASE);
            loader_gate.resume();
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        std::string hook_note;
        const auto loader = launcher::validated_remote_load_library(pi.hProcess, &hook_note);
        if (!hook_note.empty()) {
            logging::log(logging::Level::warning, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: {}", hook_note);
        }

        HANDLE h_loader_thread = CreateRemoteThread(pi.hProcess, nullptr, 0,
            reinterpret_cast<LPTHREAD_START_ROUTINE>(loader), remote_path, 0, nullptr);
        if (!h_loader_thread) {
            logging::write(logging::Level::error, logging::Channel::runtime,
                "[Splitscreen] spawn_p2: CreateRemoteThread for LoadLibraryW failed");
            VirtualFreeEx(pi.hProcess, remote_path, 0, MEM_RELEASE);
            loader_gate.resume();
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            ctx_ref.join_prompt.reset();
            ctx_ref.pending_restore_host.store(true);
            sync_atomics(ctx_ref);
            return;
        }

        WaitForSingleObject(h_loader_thread, 15000);
        CloseHandle(h_loader_thread);
        VirtualFreeEx(pi.hProcess, remote_path, 0, MEM_RELEASE);

        // Locate remote ReSkate.dll base
        std::uintptr_t remote_dll_base = 0;
        std::vector<HMODULE> modules(512);
        DWORD needed = 0;
        for (int attempt = 0; attempt < 8 && !remote_dll_base; ++attempt) {
            if (EnumProcessModulesEx(pi.hProcess, modules.data(), static_cast<DWORD>(modules.size() * sizeof(HMODULE)), &needed, LIST_MODULES_DEFAULT)) {
                modules.resize(needed / sizeof(HMODULE));
                wchar_t mod_name[MAX_PATH]{};
                for (auto mod : modules) {
                    if (GetModuleFileNameExW(pi.hProcess, mod, mod_name, MAX_PATH)) {
                        if (_wcsicmp(mod_name, dll_path) == 0) {
                            remote_dll_base = reinterpret_cast<std::uintptr_t>(mod);
                            break;
                        }
                    }
                }
            }
            if (!remote_dll_base) std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }

        // Call DingoSDKDebugInitialize in child process
        if (remote_dll_base) {
            auto local_init_proc = reinterpret_cast<std::uintptr_t>(GetProcAddress(h_self, "DingoSDKDebugInitialize"));
            if (local_init_proc) {
                auto init_rva = local_init_proc - reinterpret_cast<std::uintptr_t>(h_self);
                auto remote_init_addr = remote_dll_base + init_rva;
                HANDLE h_init_thread = CreateRemoteThread(pi.hProcess, nullptr, 0,
                    reinterpret_cast<LPTHREAD_START_ROUTINE>(remote_init_addr), nullptr, 0, nullptr);
                if (h_init_thread) {
                    WaitForSingleObject(h_init_thread, 15000);
                    CloseHandle(h_init_thread);
                    logging::write(logging::Level::info, logging::Channel::runtime,
                        "[Splitscreen] spawn_p2: Successfully initialized ReSkate.dll in secondary instance");
                }
            }
        }

        loader_gate.resume();

        {
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.child_process = pi.hProcess;
            ctx_ref.child_thread = pi.hThread;
            ctx_ref.child_pid = pi.dwProcessId;
            sync_atomics(ctx_ref);
        }

        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] spawn_p2: Secondary instance running (PID {}). Waiting for window...", pi.dwProcessId);

        // Wait up to 30 seconds for secondary instance window to appear and tile it
        HWND child_wnd = nullptr;
        for (int i = 0; i < 300 && !child_wnd; ++i) {
            DWORD exit_code = 0;
            if (GetExitCodeProcess(pi.hProcess, &exit_code) && exit_code != STILL_ACTIVE) {
                logging::log(logging::Level::error, logging::Channel::runtime,
                    "[Splitscreen] spawn_p2: Secondary instance terminated prematurely with code {:#x} after {} ms",
                    exit_code, (i + 1) * 100);
                break;
            }
            if (verbose && (i % 20 == 0)) {
                logging::log(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] [Verbose] spawn_p2: Polling for window (attempt {}/300, PID {} still running)...",
                    i + 1, pi.dwProcessId);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            child_wnd = find_child_process_window(pi.dwProcessId);
        }

        {
            auto& ctx_ref = ctx();
            std::lock_guard ctx_lock(ctx_ref.mutex);
            ctx_ref.is_spawning.store(false);
            if (child_wnd) {
                ctx_ref.pending_tile_windows.store(true);
                logging::write(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] spawn_p2: Secondary instance window tiled successfully");
            } else {
                logging::write(logging::Level::warning, logging::Channel::runtime,
                    "[Splitscreen] spawn_p2: Failed to acquire secondary window or child exited; restoring host window");
                ctx_ref.join_prompt.reset();
                ctx_ref.pending_restore_host.store(true);
                if (pi.hProcess) CloseHandle(pi.hProcess);
                if (pi.hThread) CloseHandle(pi.hThread);
                ctx_ref.child_process = nullptr;
                ctx_ref.child_thread = nullptr;
                ctx_ref.child_pid = 0;
            }
            sync_atomics(ctx_ref);
        }
    }).detach();
}

void despawn_p2() noexcept {
    auto& c = ctx();
    HANDLE proc_to_close = nullptr;
    HANDLE thread_to_close = nullptr;
    DWORD pid_to_close = 0;
    {
        std::lock_guard lock(c.mutex);
        c.is_spawning.store(false);
        c.join_prompt.reset();
        c.windows_tiled = false;
        restore_graphics_overrides(c);
        if (c.child_process) {
            proc_to_close = c.child_process;
            thread_to_close = c.child_thread;
            pid_to_close = c.child_pid;
            c.child_process = nullptr;
            c.child_thread = nullptr;
            c.child_pid = 0;
            c.child_window = nullptr;
        }
        sync_atomics(c);
    }

    destroy_backdrop_window(c);
    destroy_loading_banner(c);
    restore_host_window(c);
    restore_cpu();

    if (proc_to_close) {
        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] despawn_p2: Terminating child process (PID {})", pid_to_close);

        const HWND guest_hwnd = find_child_process_window(pid_to_close);
        if (guest_hwnd) {
            PostMessageW(guest_hwnd, WM_CLOSE, 0, 0);
        }

        if (WaitForSingleObject(proc_to_close, 2000) != WAIT_OBJECT_0) {
            TerminateProcess(proc_to_close, 0);
        }

        CloseHandle(proc_to_close);
        if (thread_to_close) CloseHandle(thread_to_close);
    }
}

void teleport_p2_to_p1() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    logging::write(logging::Level::info, logging::Channel::runtime,
        "[Splitscreen] teleport_p2_to_p1 requested");
}

std::uint32_t get_player_pad(std::uint32_t player_slot) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (player_slot == 0) return c.p1_pad;
    return c.p2_pad;
}

void set_player_pad(std::uint32_t player_slot, std::uint32_t pad_slot) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (pad_slot > 3) return;
    if (player_slot == 0) {
        c.p1_pad = pad_slot;
    } else {
        c.p2_pad = pad_slot;
    }
    sync_atomics(c);
}

std::uint32_t next_connected_pad(std::uint32_t current_pad) noexcept {
    for (std::uint32_t offset = 1; offset <= 4; ++offset) {
        const std::uint32_t candidate = (current_pad + offset) % 4;
        if (is_pad_connected(candidate)) return candidate;
    }
    return current_pad;
}

bool is_optimize_graphics() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.optimize_graphics;
}

void set_optimize_graphics(bool enabled) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return; // P1 only (Decision 56, Decision 59)
    c.optimize_graphics = enabled;
    c.pending_preset_update.store(true, std::memory_order_relaxed);
    if (c.ipc_state) {
        c.ipc_state->optimize_graphics = enabled;
        ++c.ipc_state->sequence;
    }
}

std::string get_graphics_preset() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.graphics_preset;
}

void set_graphics_preset(std::string_view preset) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return; // P1 only (Decision 56, Decision 59)
    c.graphics_preset = std::string(preset);
    c.pending_preset_update.store(true, std::memory_order_relaxed);
    if (c.ipc_state) {
        strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
        c.ipc_state->optimize_graphics = c.optimize_graphics;
        ++c.ipc_state->sequence;
    }
}

std::vector<std::string> get_graphics_presets() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (!c.discovered_presets.empty()) {
        return c.discovered_presets;
    }
    return default_graphics_presets();
}

void cycle_next_graphics_preset() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return; // P1 only (Decision 56, Decision 59)
    const auto available = !c.discovered_presets.empty() ? c.discovered_presets : default_graphics_presets();
    c.graphics_preset = next_graphics_preset(c.graphics_preset, available);
    c.pending_preset_update.store(true, std::memory_order_relaxed);
    if (c.ipc_state) {
        strncpy_s(c.ipc_state->graphics_preset, c.graphics_preset.c_str(), sizeof(c.ipc_state->graphics_preset) - 1);
        c.ipc_state->optimize_graphics = c.optimize_graphics;
        ++c.ipc_state->sequence;
    }
}

void set_discovered_presets(const std::vector<std::string>& presets) noexcept {
    if (presets.empty()) return;
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    c.discovered_presets = presets;
}

bool is_show_fps() noexcept {
    return g_show_fps.load(std::memory_order_relaxed);
}

void set_show_fps(bool show) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    if (c.is_guest) return; // P1 only
    c.show_fps = show;
    g_show_fps.store(show, std::memory_order_relaxed);
    c.pending_fps_update.store(true, std::memory_order_relaxed);
    if (c.ipc_state) {
        c.ipc_state->show_fps = show;
        ++c.ipc_state->sequence;
    }
}

bool is_hdr_enabled() noexcept {
    auto& c = ctx();
    if (c.hdr_enabled) return true;
    return detect_system_hdr();
}

void set_hdr_enabled(bool enabled) noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    c.hdr_enabled = enabled;
    if (c.ipc_state) {
        c.ipc_state->hdr_enabled = enabled;
        ++c.ipc_state->sequence;
    }
}

JoinPromptState get_join_prompt_state() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    return c.join_prompt.state();
}

std::string status_string() noexcept {
    auto& c = ctx();
    std::lock_guard lock(c.mutex);
    const char* role = c.is_guest ? "Guest (Instance 2)" : "Host (Instance 1)";
    const char* p2_status = c.is_spawning.load() ? "Spawning..." : (c.child_process ? "Running" : (c.join_prompt.is_armed() ? "Armed (Press START again)" : "Idle"));
    return std::format(
        "Multi-Instance [{}] | P1: Pad {} | P2: Pad {} ({}) | Layout: {} | Aspect: {} | OptGraphics: {} | HDR: {} | FPS: {} | Audio: {}",
        role, c.p1_pad + 1, c.p2_pad + 1, p2_status, layout_name(c.layout),
        c.preserve_aspect_ratio ? "16:9 Preserved" : "Fill Screen",
        c.optimize_graphics ? c.graphics_preset : "Disabled",
        c.hdr_enabled ? "Enabled" : "Disabled",
        c.show_fps ? "On" : "Off",
        audio_mode_name(c.audio_mode));
}

} // namespace dingosdk::splitscreen
