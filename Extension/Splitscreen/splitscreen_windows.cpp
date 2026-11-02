#include "splitscreen_internal.h"
#include "splitscreen_model.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/path_text.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/UI/Overlay/overlay_internal.h"
#include <atomic>
#include <cstdint>
#include <vector>
#include <Windows.h>

namespace dingosdk::splitscreen::detail {
namespace {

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

} // namespace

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

} // namespace dingosdk::splitscreen::detail
