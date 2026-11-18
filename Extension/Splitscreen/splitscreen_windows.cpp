#include "splitscreen_internal.h"
#include "splitscreen_model.h"
#include "splitscreen_service.h"
#include "Engine/Core/Log/logging.h"
#include "Engine/Core/Platform/path_text.h"
#include "Extension/UI/Overlay/overlay.h"
#include "Extension/UI/Overlay/overlay_internal.h"
#include "Extension/Customization/item_browser.h"
#include "Extension/UI/NativeMenu/native_menu.h"
#include "Extension/Scripting/lua_startup.h"
#include <atomic>
#include <cstdint>
#include <format>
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
    if (msg == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATEANDEAT;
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
        const auto slot_val = static_cast<std::uint32_t>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        const std::uint32_t player_num = (slot_val >= 1 && slot_val <= 3) ? (slot_val + 1) : 2;
        COLORREF player_color = RGB(0, 210, 255); // Default P1 Cyan
        if (player_num == 2) {
            player_color = RGB(255, 153, 0); // P2 Orange
        } else if (player_num == 3) {
            player_color = RGB(0, 255, 102); // P3 Lime Green
        } else if (player_num == 4) {
            player_color = RGB(255, 0, 170); // P4 Magenta / Pink
        }
        SetTextColor(hdc, player_color);
        HFONT font = CreateFontW(28, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Arial");
        HGDIOBJ old_font = SelectObject(hdc, font);

        const std::wstring title_str = std::format(L"PLAYER {} JOINING...", player_num);

        RECT text_rect = r;
        text_rect.top = (r.bottom - r.top) / 2 - 35;
        DrawTextW(hdc, title_str.c_str(), -1, &text_rect, DT_CENTER | DT_SINGLELINE);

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
    wc.hbrBackground = CreateSolidBrush(RGB(15, 17, 23));
    RegisterClassExW(&wc);
    registered = true;
}

} // namespace

void create_loading_banner_window(ServiceContext& c, const ViewportRect& vp, int monitor_left, int monitor_top, std::uint32_t slot) noexcept {
    register_banner_class();
    const std::size_t idx = (slot >= 1 && slot <= 3) ? (slot - 1) : 0;
    HWND& banner_slot = c.banner_windows[idx];
    if (!banner_slot || !IsWindow(banner_slot)) {
        const std::wstring wtitle = std::format(L"Player {} Joining...", slot + 1);
        banner_slot = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"ReSkateSplitscreenBanner",
            wtitle.c_str(),
            WS_POPUP,
            monitor_left + static_cast<int>(vp.x),
            monitor_top + static_cast<int>(vp.y),
            static_cast<int>(vp.width),
            static_cast<int>(vp.height),
            nullptr,
            nullptr,
            GetModuleHandleW(nullptr),
            nullptr);
        SetWindowLongPtrW(banner_slot, GWLP_USERDATA, static_cast<LONG_PTR>(slot));
        if (idx == 0) {
            c.banner_window = banner_slot;
            g_banner_window.store(c.banner_window, std::memory_order_relaxed);
        }
    }
    if (banner_slot) {
        SetWindowPos(
            banner_slot,
            HWND_TOPMOST,
            monitor_left + static_cast<int>(vp.x),
            monitor_top + static_cast<int>(vp.y),
            static_cast<int>(vp.width),
            static_cast<int>(vp.height),
            SWP_NOACTIVATE | SWP_SHOWWINDOW);
        InvalidateRect(banner_slot, nullptr, TRUE);
        UpdateWindow(banner_slot);
    }
}

void destroy_loading_banner_for_slot(ServiceContext& c, std::uint32_t slot) noexcept {
    const std::size_t idx = (slot >= 1 && slot <= 3) ? (slot - 1) : 0;
    HWND& banner_slot = c.banner_windows[idx];
    if (banner_slot) {
        if (IsWindow(banner_slot)) {
            ShowWindow(banner_slot, SW_HIDE);
            if (GetWindowThreadProcessId(banner_slot, nullptr) == GetCurrentThreadId()) {
                DestroyWindow(banner_slot);
            } else {
                PostMessageW(banner_slot, WM_CLOSE, 0, 0);
            }
        }
        banner_slot = nullptr;
        if (idx == 0) {
            c.banner_window = nullptr;
            g_banner_window.store(nullptr, std::memory_order_relaxed);
        }
    }
}

namespace {

// Stylized backdrop window matching Skate's pause menu aesthetic (rich dark slate) to frame viewports
// and occlude the Windows taskbar and any uncovered monitor areas (Slice 1.9, Decision 57).
LRESULT CALLBACK backdrop_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATEANDEAT;
    }
    if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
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

        // Subtle sleek divider framing along the active split axis (Decision 57, 75)
        const auto& c = ctx();
        const auto mon_idx = static_cast<std::size_t>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

        // Determine how many active players are assigned to this monitor
        std::size_t players_on_this_mon = 0;
        if (c.layout != Layout::multi_monitor) {
            // In single-display layout, all active players share c.p1_monitor
            if (mon_idx == c.p1_monitor) {
                players_on_this_mon = total_active_players(c);
            }
        } else {
            // In multi-monitor layout, count players whose assigned monitor is mon_idx
            const std::array<std::uint32_t, 4> p_mons{c.p1_monitor, c.p2_monitor, c.p3_monitor, c.p4_monitor};
            if (c.ipc_state) {
                for (std::size_t s = 0; s < 4; ++s) {
                    if (c.ipc_state->active_slots[s] && p_mons[s] == mon_idx) {
                        ++players_on_this_mon;
                    }
                }
            } else {
                if (c.p1_monitor == mon_idx) ++players_on_this_mon;
                for (std::size_t i = 0; i < 3; ++i) {
                    if ((c.guests[i].process || c.guests[i].is_spawning.load()) && p_mons[i + 1] == mon_idx) {
                        ++players_on_this_mon;
                    }
                }
            }
        }

        if (players_on_this_mon == 3) {
            // Top Host T-Split: full horizontal line at H/2, vertical divider from H/2 to bottom at W/2
            HPEN border_pen = CreatePen(PS_SOLID, 1, RGB(28, 36, 48));
            HGDIOBJ old_pen = SelectObject(hdc, border_pen);
            MoveToEx(hdc, r.left, (r.top + r.bottom) / 2, nullptr);
            LineTo(hdc, r.right, (r.top + r.bottom) / 2);
            MoveToEx(hdc, (r.left + r.right) / 2, (r.top + r.bottom) / 2, nullptr);
            LineTo(hdc, (r.left + r.right) / 2, r.bottom);
            SelectObject(hdc, old_pen);
            DeleteObject(border_pen);
        } else if (players_on_this_mon >= 4) {
            // 2x2 Quadrant Grid: crosshair lines
            HPEN border_pen = CreatePen(PS_SOLID, 1, RGB(28, 36, 48));
            HGDIOBJ old_pen = SelectObject(hdc, border_pen);
            MoveToEx(hdc, r.left, (r.top + r.bottom) / 2, nullptr);
            LineTo(hdc, r.right, (r.top + r.bottom) / 2);
            MoveToEx(hdc, (r.left + r.right) / 2, r.top, nullptr);
            LineTo(hdc, (r.left + r.right) / 2, r.bottom);
            SelectObject(hdc, old_pen);
            DeleteObject(border_pen);
        } else if (players_on_this_mon == 2) {
            const Layout lay = c.layout;
            const bool draw_vert = (lay == Layout::vertical);
            const bool draw_horiz = !draw_vert; // Horizontal or Multi-Monitor
            if (draw_horiz || draw_vert) {
                HPEN border_pen = CreatePen(PS_SOLID, 1, RGB(28, 36, 48));
                HGDIOBJ old_pen = SelectObject(hdc, border_pen);
                if (draw_horiz) {
                    MoveToEx(hdc, r.left, (r.top + r.bottom) / 2, nullptr);
                    LineTo(hdc, r.right, (r.top + r.bottom) / 2);
                }
                if (draw_vert) {
                    MoveToEx(hdc, (r.left + r.right) / 2, r.top, nullptr);
                    LineTo(hdc, (r.left + r.right) / 2, r.bottom);
                }
                SelectObject(hdc, old_pen);
                DeleteObject(border_pen);
            }
        }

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
    wc.hbrBackground = CreateSolidBrush(RGB(14, 18, 24));
    RegisterClassExW(&wc);
    registered = true;
}

void create_or_update_backdrop_window(HWND& backdrop_hwnd, std::atomic<HWND>& atomic_slot, const RECT& mon_rect, std::size_t mon_idx = 0) noexcept {
    register_backdrop_class();
    const int w = mon_rect.right - mon_rect.left;
    const int h = mon_rect.bottom - mon_rect.top;
    if (!backdrop_hwnd || !IsWindow(backdrop_hwnd)) {
        backdrop_hwnd = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            L"ReSkateSplitscreenBackdrop",
            L"",
            WS_POPUP,
            mon_rect.left,
            mon_rect.top,
            w,
            h,
            nullptr,
            nullptr,
            GetModuleHandleW(nullptr),
            nullptr);
        atomic_slot.store(backdrop_hwnd, std::memory_order_relaxed);
    }
    if (backdrop_hwnd) {
        SetWindowLongPtrW(backdrop_hwnd, GWLP_USERDATA, static_cast<LONG_PTR>(mon_idx));
        SetWindowPos(
            backdrop_hwnd,
            HWND_TOPMOST,
            mon_rect.left,
            mon_rect.top,
            w,
            h,
            SWP_NOACTIVATE | SWP_SHOWWINDOW);
        InvalidateRect(backdrop_hwnd, nullptr, TRUE);
        UpdateWindow(backdrop_hwnd);
    }
}

void destroy_single_backdrop_window(HWND& backdrop_hwnd, std::atomic<HWND>& atomic_slot) noexcept {
    if (backdrop_hwnd) {
        if (IsWindow(backdrop_hwnd)) {
            ShowWindow(backdrop_hwnd, SW_HIDE);
            if (GetWindowThreadProcessId(backdrop_hwnd, nullptr) == GetCurrentThreadId()) {
                DestroyWindow(backdrop_hwnd);
            } else {
                PostMessageW(backdrop_hwnd, WM_CLOSE, 0, 0);
            }
        }
        backdrop_hwnd = nullptr;
        atomic_slot.store(nullptr, std::memory_order_relaxed);
    }
}

// Topmost monitor identification card rendered on each connected display for 4 seconds
LRESULT CALLBACK identify_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATEANDEAT;
    }
    if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN) {
        return 0;
    }
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT r;
        GetClientRect(hwnd, &r);

        HBRUSH bg = CreateSolidBrush(RGB(14, 18, 24));
        FillRect(hdc, &r, bg);
        DeleteObject(bg);

        HPEN border_pen = CreatePen(PS_SOLID, 3, RGB(0, 210, 255));
        HGDIOBJ old_pen = SelectObject(hdc, border_pen);
        HGDIOBJ old_brush = SelectObject(hdc, GetStockObject(NULL_BRUSH));
        Rectangle(hdc, r.left + 1, r.top + 1, r.right - 1, r.bottom - 1);
        SelectObject(hdc, old_brush);
        SelectObject(hdc, old_pen);
        DeleteObject(border_pen);

        const auto mon_idx = static_cast<std::size_t>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        wchar_t title_buf[256]{};
        GetWindowTextW(hwnd, title_buf, 256);

        SetBkMode(hdc, TRANSPARENT);
        SetTextColor(hdc, RGB(0, 210, 255));
        HFONT big_font = CreateFontW(68, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Arial");
        HGDIOBJ old_font = SelectObject(hdc, big_font);

        const std::wstring header = std::format(L"MONITOR {}", mon_idx + 1);
        RECT header_rect = r;
        header_rect.top = 28;
        header_rect.bottom = 104;
        DrawTextW(hdc, header.c_str(), -1, &header_rect, DT_CENTER | DT_SINGLELINE | DT_VCENTER);

        SetTextColor(hdc, RGB(235, 240, 248));
        HFONT sub_font = CreateFontW(24, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Arial");
        SelectObject(hdc, sub_font);

        RECT sub_rect = r;
        sub_rect.top = 114;
        sub_rect.bottom = 160;
        DrawTextW(hdc, title_buf, -1, &sub_rect, DT_CENTER | DT_SINGLELINE | DT_VCENTER);

        const bool hdr_on = is_monitor_hdr_enabled(mon_idx);
        SetTextColor(hdc, hdr_on ? RGB(90, 235, 150) : RGB(165, 175, 190));
        HFONT hdr_font = CreateFontW(20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Arial");
        SelectObject(hdc, hdr_font);

        const std::wstring hdr_line = std::format(L"Splitscreen HDR: {}", hdr_on ? L"ON" : L"OFF");
        RECT hdr_rect = r;
        hdr_rect.top = 166;
        hdr_rect.bottom = 212;
        DrawTextW(hdc, hdr_line.c_str(), -1, &hdr_rect, DT_CENTER | DT_SINGLELINE | DT_VCENTER);

        SelectObject(hdc, old_font);
        DeleteObject(big_font);
        DeleteObject(sub_font);
        DeleteObject(hdr_font);

        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_ERASEBKGND) return 1;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void register_identify_class() noexcept {
    static bool registered = false;
    if (registered) return;
    WNDCLASSEXW wc{sizeof(WNDCLASSEXW)};
    wc.lpfnWndProc = identify_wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"ReSkateMonitorIdentify";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(14, 18, 24));
    RegisterClassExW(&wc);
    registered = true;
}

bool is_aux_splitscreen_window(HWND hwnd) noexcept {
    if (!hwnd) return false;
    for (std::size_t m = 0; m < 4; ++m) {
        if (hwnd == g_backdrop_windows[m].load(std::memory_order_relaxed)) return true;
    }
    if (hwnd == g_backdrop_window.load(std::memory_order_relaxed) ||
        hwnd == g_backdrop_window_secondary.load(std::memory_order_relaxed) ||
        hwnd == g_banner_window.load(std::memory_order_relaxed)) {
        return true;
    }
    const auto& c = ctx();
    for (std::size_t m = 0; m < 4; ++m) {
        if (hwnd == c.backdrop_windows[m]) return true;
    }
    for (std::size_t s = 0; s < 3; ++s) {
        if (hwnd == c.banner_windows[s]) return true;
    }
    wchar_t class_name[64]{};
    if (GetClassNameW(hwnd, class_name, 64) > 0 &&
        (wcscmp(class_name, L"ReSkateMonitorIdentify") == 0 ||
         wcscmp(class_name, L"ReSkateSplitscreenBanner") == 0 ||
         wcscmp(class_name, L"ReSkateSplitscreenBackdrop") == 0)) {
        return true;
    }
    return false;
}

} // namespace

void destroy_identify_windows(ServiceContext& c) noexcept {
    for (HWND hwnd : c.identify_windows) {
        if (hwnd && IsWindow(hwnd)) {
            ShowWindow(hwnd, SW_HIDE);
            if (GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId()) {
                DestroyWindow(hwnd);
            } else {
                PostMessageW(hwnd, WM_CLOSE, 0, 0);
            }
        }
    }
    c.identify_windows.clear();
    c.identify_until_ms = 0;
}

void update_identify_windows(ServiceContext& c) noexcept {
    const auto now_ms = static_cast<std::uint64_t>(GetTickCount64());
    if (c.pending_identify_monitors.exchange(false)) {
        destroy_identify_windows(c);
        register_identify_class();
        const auto rects = enumerate_monitors();
        const auto infos = get_monitors_info();
        const std::size_t cnt = std::min(rects.size(), infos.size());
        constexpr int card_w = 640;
        constexpr int card_h = 230;
        for (std::size_t i = 0; i < cnt; ++i) {
            const auto& r = rects[i];
            const auto& info = infos[i];
            const int mon_w = r.right - r.left;
            const int mon_h = r.bottom - r.top;
            const int x = r.left + (mon_w - card_w) / 2;
            const int y = r.top + (mon_h - card_h) / 2;
            const std::string sub = std::format("{} ({}x{}{})",
                info.name, info.width, info.height, info.is_primary ? ", Primary" : "");
            const std::wstring wsub(sub.begin(), sub.end());
            HWND hwnd = CreateWindowExW(
                WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                L"ReSkateMonitorIdentify",
                wsub.c_str(),
                WS_POPUP,
                x, y, card_w, card_h,
                nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
            if (hwnd) {
                SetWindowLongPtrW(hwnd, GWLP_USERDATA, static_cast<LONG_PTR>(i));
                SetWindowPos(hwnd, HWND_TOPMOST, x, y, card_w, card_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
                InvalidateRect(hwnd, nullptr, TRUE);
                UpdateWindow(hwnd);
                c.identify_windows.push_back(hwnd);
            }
        }
        c.identify_until_ms = now_ms + 4000;
    }

    if (!c.identify_windows.empty()) {
        if (now_ms >= c.identify_until_ms) {
            destroy_identify_windows(c);
        } else {
            for (HWND hwnd : c.identify_windows) {
                if (hwnd && IsWindow(hwnd)) {
                    MSG msg;
                    while (PeekMessageW(&msg, hwnd, 0, 0, PM_REMOVE)) {
                        TranslateMessage(&msg);
                        DispatchMessageW(&msg);
                    }
                    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                }
            }
        }
    }
}

void destroy_loading_banner(ServiceContext& c) noexcept {
    for (std::uint32_t s = 1; s <= 3; ++s) {
        destroy_loading_banner_for_slot(c, s);
    }
}

void destroy_backdrop_window(ServiceContext& c) noexcept {
    for (std::size_t m = 0; m < 4; ++m) {
        destroy_single_backdrop_window(c.backdrop_windows[m], g_backdrop_windows[m]);
    }
    c.backdrop_window = nullptr;
    c.backdrop_window_secondary = nullptr;
    g_backdrop_window.store(nullptr, std::memory_order_relaxed);
    g_backdrop_window_secondary.store(nullptr, std::memory_order_relaxed);
}

// Finds the top-level main window belonging to the current process
HWND find_current_process_window() noexcept {
    auto& c = ctx();
    if (c.host_window && IsWindow(c.host_window) && !is_aux_splitscreen_window(c.host_window)) {
        return c.host_window;
    }

    const HWND overlay_wnd = overlay::detail::state().window.load(std::memory_order_relaxed);
    if (overlay_wnd && IsWindow(overlay_wnd) && !is_aux_splitscreen_window(overlay_wnd)) {
        if (!c.host_window) c.host_window = overlay_wnd;
        return overlay_wnd;
    }

    static std::atomic<HWND> s_cached_process_window{nullptr};
    HWND cached = s_cached_process_window.load(std::memory_order_relaxed);
    if (cached && IsWindow(cached) && !is_aux_splitscreen_window(cached)) return cached;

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
                wcscmp(class_name, L"ReSkateSplitscreenBackdrop") == 0 ||
                wcscmp(class_name, L"ReSkateMonitorIdentify") == 0) return TRUE;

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
    DWORD wnd_pid = 0;
    if (c.child_window && IsWindow(c.child_window)) {
        GetWindowThreadProcessId(c.child_window, &wnd_pid);
        if (wnd_pid == child_pid) return c.child_window;
    }
    for (const auto& g : c.guests) {
        if (g.window && IsWindow(g.window)) {
            GetWindowThreadProcessId(g.window, &wnd_pid);
            if (wnd_pid == child_pid) return g.window;
        }
    }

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
                wcscmp(class_name, L"ReSkateSplitscreenBackdrop") == 0 ||
                wcscmp(class_name, L"ReSkateMonitorIdentify") == 0) return TRUE;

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
        for (auto& g : c.guests) {
            if (g.pid == child_pid) {
                g.window = data.result_hwnd;
                break;
            }
        }
        sync_legacy_child_fields(c);
    }
    return data.result_hwnd;
}

// Enumerate attached physical displays using full monitor bounding rects (rcMonitor, including taskbar area)
std::vector<RECT> enumerate_monitors() noexcept {
    std::vector<RECT> monitors;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hmon, HDC, LPRECT lprc, LPARAM dwData) -> BOOL {
        auto* list = reinterpret_cast<std::vector<RECT>*>(dwData);
        MONITORINFO mi{sizeof(MONITORINFO)};
        if (GetMonitorInfoW(hmon, &mi)) {
            list->push_back(mi.rcMonitor);
        } else if (lprc) {
            list->push_back(*lprc);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&monitors));
    return monitors;
}

std::size_t get_window_monitor_index(HWND hwnd) noexcept {
    const auto monitors = enumerate_monitors();
    if (monitors.empty()) return 0;
    const HWND target = (hwnd && IsWindow(hwnd)) ? hwnd : get_effective_game_window();
    const HMONITOR mon = MonitorFromWindow(target, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(MONITORINFO)};
    if (GetMonitorInfoW(mon, &mi)) {
        for (std::size_t i = 0; i < monitors.size(); ++i) {
            if (monitors[i].left == mi.rcMonitor.left &&
                monitors[i].top == mi.rcMonitor.top &&
                monitors[i].right == mi.rcMonitor.right &&
                monitors[i].bottom == mi.rcMonitor.bottom) {
                return i;
            }
        }
    }
    return 0;
}

void make_borderless(HWND hwnd) noexcept {
    if (!hwnd) return;
    if (IsZoomed(hwnd)) {
        ShowWindow(hwnd, SW_RESTORE);
    }
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    LONG_PTR ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    const LONG_PTR stripped_ex = ex_style & ~(WS_EX_WINDOWEDGE | WS_EX_CLIENTEDGE | WS_EX_DLGMODALFRAME);
    bool changed = false;
    if ((style & (WS_CAPTION | WS_THICKFRAME | WS_MAXIMIZE)) != 0 || (style & WS_POPUP) == 0) {
        style &= ~(WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_MAXIMIZE);
        style |= WS_POPUP;
        SetWindowLongPtrW(hwnd, GWL_STYLE, style);
        changed = true;
    }
    if (stripped_ex != ex_style) {
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, stripped_ex);
        changed = true;
    }
    if (changed) {
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE);
    }
}

void tile_windows_edge_to_edge(ServiceContext& c) noexcept {
    if (!c.host_window || !IsWindow(c.host_window) || is_aux_splitscreen_window(c.host_window)) {
        c.host_window = get_effective_game_window();
    }
    if (!c.host_window) return;

    // Save original placement and styles if not yet saved
    if (!c.original_placement_saved) {
        GetWindowRect(c.host_window, &c.original_host_rect);
        c.original_host_style = GetWindowLongPtrW(c.host_window, GWL_STYLE);
        c.original_host_ex_style = GetWindowLongPtrW(c.host_window, GWL_EXSTYLE);
        c.original_placement_saved = true;
    }

    make_borderless(c.host_window);

    const auto monitors = enumerate_monitors();
    const std::uint32_t prev_host_mon = c.host_monitor_index;

    bool active_slots[4]{true, false, false, false};
    for (std::size_t i = 0; i < 3; ++i) {
        active_slots[i + 1] = (c.guests[i].pid != 0 || c.guests[i].is_spawning.load(std::memory_order_relaxed));
    }

    const std::uint32_t p_mons[4]{c.p1_monitor, c.p2_monitor, c.p3_monitor, c.p4_monitor};
    const auto assigned_vps = compute_assigned_viewports_win32(
        monitors, active_slots, p_mons, c.layout, c.preserve_aspect_ratio, c.monitor_layouts.data());

    // Update backdrop windows for occupied monitors
    for (std::size_t m = 0; m < 4; ++m) {
        bool monitor_occupied = false;
        if (m < monitors.size()) {
            for (const auto& avp : assigned_vps) {
                if (avp.monitor_idx == m) {
                    monitor_occupied = true;
                    break;
                }
            }
        }
        if (monitor_occupied) {
            create_or_update_backdrop_window(c.backdrop_windows[m], g_backdrop_windows[m], monitors[m], m);
        } else {
            destroy_single_backdrop_window(c.backdrop_windows[m], g_backdrop_windows[m]);
        }
    }
    c.backdrop_window = c.backdrop_windows[0];
    c.backdrop_window_secondary = c.backdrop_windows[1];
    g_backdrop_window.store(c.backdrop_windows[0], std::memory_order_relaxed);
    g_backdrop_window_secondary.store(c.backdrop_windows[1], std::memory_order_relaxed);

    // Position Host (Player 1 / Slot 0)
    const auto* vp0 = find_viewport_for_slot(assigned_vps, 0);
    if (vp0) {
        c.host_monitor_index = static_cast<std::uint32_t>(vp0->monitor_idx);
        c.p1_monitor = static_cast<std::uint32_t>(vp0->monitor_idx);
        const int host_w = vp0->global_rect.right - vp0->global_rect.left;
        const int host_h = vp0->global_rect.bottom - vp0->global_rect.top;
        SetWindowPos(
            c.host_window,
            HWND_TOPMOST,
            vp0->global_rect.left,
            vp0->global_rect.top,
            host_w,
            host_h,
            SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);

        static int s_last_host_w = 0;
        static int s_last_host_h = 0;
        if (host_w > 0 && host_h > 0 && (host_w != s_last_host_w || host_h != s_last_host_h)) {
            s_last_host_w = host_w;
            s_last_host_h = host_h;
            (void)lua_startup::apply_runtime_display_resolution(static_cast<unsigned>(host_w), static_cast<unsigned>(host_h));
        }

        logging::log(logging::Level::info, logging::Channel::runtime,
            "[Splitscreen] tile_windows: Host (P1) HWND {} positioned on Monitor {} at ({}, {}, {}x{})",
            static_cast<void*>(c.host_window),
            vp0->monitor_idx + 1,
            vp0->global_rect.left,
            vp0->global_rect.top,
            host_w,
            host_h);
    }

    // Position each active Guest (Slot 1, 2, 3)
    for (std::size_t i = 0; i < 3; ++i) {
        const std::uint32_t slot = static_cast<std::uint32_t>(i + 1);
        if (!active_slots[slot]) {
            destroy_loading_banner_for_slot(c, slot);
            continue;
        }

        const auto* vpk = find_viewport_for_slot(assigned_vps, slot);
        if (!vpk) continue;

        const int mon_left = (vpk->monitor_idx < monitors.size()) ? monitors[vpk->monitor_idx].left : 0;
        const int mon_top = (vpk->monitor_idx < monitors.size()) ? monitors[vpk->monitor_idx].top : 0;

        if (c.guests[i].pid != 0) {
            const HWND guest_hwnd = find_child_process_window(c.guests[i].pid);
            if (guest_hwnd) {
                c.guests[i].window = guest_hwnd;
                destroy_loading_banner_for_slot(c, slot);
                make_borderless(guest_hwnd);
                SetWindowPos(
                    guest_hwnd,
                    HWND_TOPMOST,
                    vpk->global_rect.left,
                    vpk->global_rect.top,
                    vpk->global_rect.right - vpk->global_rect.left,
                    vpk->global_rect.bottom - vpk->global_rect.top,
                    SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);

                logging::log(logging::Level::info, logging::Channel::runtime,
                    "[Splitscreen] tile_windows: Guest P{} (slot {}) HWND {} positioned on Monitor {} at ({}, {}, {}x{})",
                    slot + 1, slot,
                    static_cast<void*>(guest_hwnd),
                    vpk->monitor_idx + 1,
                    vpk->global_rect.left,
                    vpk->global_rect.top,
                    vpk->global_rect.right - vpk->global_rect.left,
                    vpk->global_rect.bottom - vpk->global_rect.top);
            } else {
                create_loading_banner_window(c, vpk->local_rect, mon_left, mon_top, slot);
            }
        } else if (c.guests[i].is_spawning.load(std::memory_order_relaxed)) {
            create_loading_banner_window(c, vpk->local_rect, mon_left, mon_top, slot);
        }
    }

    sync_legacy_child_fields(c);

    const HWND real_fg = original_get_foreground_window ? original_get_foreground_window() : GetForegroundWindow();
    bool fg_is_game = (real_fg == c.host_window);
    for (const auto& g : c.guests) {
        if (g.window && real_fg == g.window) {
            fg_is_game = true;
            break;
        }
    }
    if (!fg_is_game) {
        SetForegroundWindow(c.host_window);
    }

    if (!c.is_guest && c.ipc_state) {
        c.ipc_state->player_count = static_cast<std::uint32_t>(total_active_players(c));
        c.ipc_state->active_slots[0] = true;
        for (std::size_t i = 0; i < 3; ++i) {
            c.ipc_state->active_slots[i + 1] = active_slots[i + 1];
        }
        c.ipc_state->host_monitor_index = c.host_monitor_index;
        c.ipc_state->p1_monitor = c.p1_monitor;
        c.ipc_state->p2_monitor = c.p2_monitor;
        c.ipc_state->p3_monitor = c.p3_monitor;
        c.ipc_state->p4_monitor = c.p4_monitor;
        ++c.ipc_state->sequence;
    }
    if (prev_host_mon != c.host_monitor_index) {
        c.pending_preset_update.store(true, std::memory_order_relaxed);
    }

    c.windows_tiled = true;
    sync_atomics(c);
}

void ensure_splitscreen_z_order(ServiceContext& c) noexcept {
    if (!c.windows_tiled) return;
    if (!c.host_window || !IsWindow(c.host_window)) return;

    const HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    const HWND sec_tray = FindWindowW(L"Shell_SecondaryTrayWnd", nullptr);

    std::vector<HWND> top_guest_windows;
    for (std::size_t i = 0; i < 3; ++i) {
        if (c.guests[i].window && IsWindow(c.guests[i].window)) {
            top_guest_windows.push_back(c.guests[i].window);
        } else if (c.banner_windows[i] && IsWindow(c.banner_windows[i])) {
            top_guest_windows.push_back(c.banner_windows[i]);
        }
    }

    auto check_stack = [&](HWND backdrop, HWND expected_above_1, const std::vector<HWND>& guests_above) -> bool {
        if (!backdrop || !IsWindow(backdrop)) return true;
        if ((GetWindowLongPtrW(backdrop, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) return false;
        if (expected_above_1 && (GetWindowLongPtrW(expected_above_1, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) return false;
        for (HWND g_wnd : guests_above) {
            if (g_wnd && (GetWindowLongPtrW(g_wnd, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) return false;
        }

        bool seen_1 = (expected_above_1 == nullptr);
        std::vector<bool> seen_guests(guests_above.size(), false);
        for (HWND cur = GetWindow(backdrop, GW_HWNDPREV); cur != nullptr; cur = GetWindow(cur, GW_HWNDPREV)) {
            if (cur == expected_above_1) seen_1 = true;
            for (std::size_t idx = 0; idx < guests_above.size(); ++idx) {
                if (cur == guests_above[idx]) seen_guests[idx] = true;
            }
            bool all_guests_seen = true;
            for (bool sg : seen_guests) {
                if (!sg) { all_guests_seen = false; break; }
            }
            if (seen_1 && all_guests_seen && ((tray && cur == tray) || (sec_tray && cur == sec_tray))) {
                return false;
            }
        }
        bool all_seen = seen_1;
        for (bool sg : seen_guests) {
            if (!sg) { all_seen = false; break; }
        }
        return all_seen;
    };

    bool z_ok = true;
    for (std::size_t m = 0; m < 4; ++m) {
        if (c.backdrop_windows[m] && IsWindow(c.backdrop_windows[m])) {
            HWND exp_h = (c.p1_monitor == m) ? c.host_window : nullptr;
            std::vector<HWND> exp_g;
            for (std::size_t i = 0; i < 3; ++i) {
                const std::uint32_t g_mon = (i == 0) ? c.p2_monitor : ((i == 1) ? c.p3_monitor : c.p4_monitor);
                if (g_mon == m) {
                    if (c.guests[i].window && IsWindow(c.guests[i].window)) {
                        exp_g.push_back(c.guests[i].window);
                    } else if (c.banner_windows[i] && IsWindow(c.banner_windows[i])) {
                        exp_g.push_back(c.banner_windows[i]);
                    }
                }
            }
            if (!check_stack(c.backdrop_windows[m], exp_h, exp_g)) {
                z_ok = false;
                break;
            }
        }
    }

    if (!z_ok) {
        log_verbose("[Splitscreen] [Verbose] Restoring topmost Z-order above taskbar across monitors");
        int count_windows = 1 + static_cast<int>(top_guest_windows.size());
        for (std::size_t m = 0; m < 4; ++m) {
            if (c.backdrop_windows[m] && IsWindow(c.backdrop_windows[m])) ++count_windows;
        }
        HDWP hdwp = BeginDeferWindowPos(count_windows);
        if (hdwp && c.host_window) {
            hdwp = DeferWindowPos(hdwp, c.host_window, HWND_TOPMOST, 0, 0, 0, 0,
                SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW);
        }
        for (HWND g_wnd : top_guest_windows) {
            if (hdwp && g_wnd) {
                hdwp = DeferWindowPos(hdwp, g_wnd, HWND_TOPMOST, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW);
            }
        }
        for (std::size_t m = 0; m < 4; ++m) {
            if (hdwp && c.backdrop_windows[m] && IsWindow(c.backdrop_windows[m])) {
                HWND insert_after = !top_guest_windows.empty() ? top_guest_windows[0] : (c.host_window ? c.host_window : HWND_NOTOPMOST);
                hdwp = DeferWindowPos(hdwp, c.backdrop_windows[m], insert_after, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW);
            }
        }
        if (hdwp) {
            EndDeferWindowPos(hdwp);
        }
    }
}

void restore_host_window(ServiceContext& c) noexcept {
    destroy_backdrop_window(c);
    destroy_loading_banner(c);
    c.child_window = nullptr;
    for (auto& g : c.guests) {
        g.window = nullptr;
    }
    sync_legacy_child_fields(c);
    if (!c.host_window) {
        c.host_window = find_current_process_window();
    }
    if (c.host_window && c.original_placement_saved) {
        if (c.original_host_style != 0) {
            SetWindowLongPtrW(c.host_window, GWL_STYLE, c.original_host_style);
        }
        if (c.original_host_ex_style != 0) {
            SetWindowLongPtrW(c.host_window, GWL_EXSTYLE, c.original_host_ex_style);
        }
        const HWND insert_after = (c.original_host_ex_style & WS_EX_TOPMOST) ? HWND_TOPMOST : HWND_NOTOPMOST;
        const int w = c.original_host_rect.right - c.original_host_rect.left;
        const int h = c.original_host_rect.bottom - c.original_host_rect.top;
        SetWindowPos(
            c.host_window,
            insert_after,
            c.original_host_rect.left,
            c.original_host_rect.top,
            w,
            h,
            SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        if (w > 0 && h > 0) {
            (void)lua_startup::apply_runtime_display_resolution(static_cast<unsigned>(w), static_cast<unsigned>(h));
        }
        if (c.original_host_style & WS_MAXIMIZE) {
            ShowWindow(c.host_window, SW_MAXIMIZE);
        }
        SetForegroundWindow(c.host_window);

        c.original_placement_saved = false;
        c.windows_tiled = false;
        if (c.ipc_state) {
            c.ipc_state->player_count = 1;
            c.ipc_state->active_slots[0] = true;
            c.ipc_state->active_slots[1] = false;
            c.ipc_state->active_slots[2] = false;
            c.ipc_state->active_slots[3] = false;
            ++c.ipc_state->sequence;
        }
    }
    c.windows_tiled = false;
    sync_atomics(c);
}

HWND get_effective_game_window() noexcept {
    static std::atomic<HWND> s_cached_game_window{nullptr};
    HWND cached = s_cached_game_window.load(std::memory_order_relaxed);
    if (cached && IsWindow(cached) && !is_aux_splitscreen_window(cached)) return cached;

    const HWND overlay_wnd = overlay::detail::state().window.load(std::memory_order_relaxed);
    if (overlay_wnd && IsWindow(overlay_wnd) && !is_aux_splitscreen_window(overlay_wnd)) {
        s_cached_game_window.store(overlay_wnd, std::memory_order_relaxed);
        return overlay_wnd;
    }

    const HWND host = g_host_window.load(std::memory_order_relaxed);
    if (host && IsWindow(host) && !is_aux_splitscreen_window(host)) {
        s_cached_game_window.store(host, std::memory_order_relaxed);
        return host;
    }

    HWND proc_wnd = find_current_process_window();
    if (proc_wnd && IsWindow(proc_wnd) && !is_aux_splitscreen_window(proc_wnd)) {
        s_cached_game_window.store(proc_wnd, std::memory_order_relaxed);
        return proc_wnd;
    }

    return nullptr;
}

} // namespace dingosdk::splitscreen::detail

namespace dingosdk::splitscreen {

namespace {

std::string resolve_friendly_monitor_name(const wchar_t* gdi_device_name) noexcept {
    if (!gdi_device_name || !*gdi_device_name) return "Display";

    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) == ERROR_SUCCESS && path_count > 0) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr) == ERROR_SUCCESS) {
            paths.resize(path_count);
            for (const auto& path : paths) {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME src_name{};
                src_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                src_name.header.size = sizeof(src_name);
                src_name.header.adapterId = path.sourceInfo.adapterId;
                src_name.header.id = path.sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&src_name.header) == ERROR_SUCCESS &&
                    wcscmp(src_name.viewGdiDeviceName, gdi_device_name) == 0) {
                    DISPLAYCONFIG_TARGET_DEVICE_NAME target_name{};
                    target_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
                    target_name.header.size = sizeof(target_name);
                    target_name.header.adapterId = path.targetInfo.adapterId;
                    target_name.header.id = path.targetInfo.id;
                    if (DisplayConfigGetDeviceInfo(&target_name.header) == ERROR_SUCCESS &&
                        target_name.flags.friendlyNameFromEdid &&
                        target_name.monitorFriendlyDeviceName[0] != L'\0') {
                        return path_utf8(target_name.monitorFriendlyDeviceName);
                    }
                }
            }
        }
    }

    DISPLAY_DEVICEW dd{sizeof(DISPLAY_DEVICEW)};
    if (EnumDisplayDevicesW(gdi_device_name, 0, &dd, 0) && dd.DeviceString[0] != L'\0') {
        return path_utf8(dd.DeviceString);
    }
    return "Generic Display";
}

} // namespace

std::vector<MonitorInfo> get_monitors_info() noexcept {
    std::vector<MonitorInfo> list;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hmon, HDC, LPRECT lprc, LPARAM dwData) -> BOOL {
        auto* out = reinterpret_cast<std::vector<MonitorInfo>*>(dwData);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(MONITORINFOEXW);
        MonitorInfo info{};
        info.index = out->size();
        if (GetMonitorInfoW(hmon, &mi)) {
            info.width = static_cast<std::uint32_t>(mi.rcMonitor.right - mi.rcMonitor.left);
            info.height = static_cast<std::uint32_t>(mi.rcMonitor.bottom - mi.rcMonitor.top);
            info.is_primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            info.name = resolve_friendly_monitor_name(mi.szDevice);
        } else if (lprc) {
            info.width = static_cast<std::uint32_t>(lprc->right - lprc->left);
            info.height = static_cast<std::uint32_t>(lprc->bottom - lprc->top);
            info.name = "Generic Display";
        }
        out->push_back(std::move(info));
        return TRUE;
    }, reinterpret_cast<LPARAM>(&list));
    return list;
}

void identify_monitors() noexcept {
    auto& c = detail::ctx();
    c.pending_identify_monitors.store(true, std::memory_order_relaxed);
}

std::uint32_t get_primary_monitor() noexcept {
    const auto list = get_monitors_info();
    for (const auto& m : list) {
        if (m.is_primary) {
            return static_cast<std::uint32_t>(m.index);
        }
    }
    auto& c = detail::ctx();
    return static_cast<std::uint32_t>(detail::get_window_monitor_index(c.host_window));
}

bool is_monitor_windows_hdr_enabled(std::size_t monitor_index) noexcept {
    struct MonGdi {
        std::size_t target_idx;
        std::size_t cur_idx{0};
        std::wstring gdi_name;
    } data{monitor_index};

    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hmon, HDC, LPRECT, LPARAM dwData) -> BOOL {
        auto* d = reinterpret_cast<MonGdi*>(dwData);
        if (d->cur_idx == d->target_idx) {
            MONITORINFOEXW mi{};
            mi.cbSize = sizeof(MONITORINFOEXW);
            if (GetMonitorInfoW(hmon, &mi)) {
                d->gdi_name = mi.szDevice;
            }
            return FALSE;
        }
        ++d->cur_idx;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&data));

    if (data.gdi_name.empty()) return false;

    UINT32 path_count = 0;
    UINT32 mode_count = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &path_count, &mode_count) == ERROR_SUCCESS && path_count > 0) {
        std::vector<DISPLAYCONFIG_PATH_INFO> paths(path_count);
        std::vector<DISPLAYCONFIG_MODE_INFO> modes(mode_count);
        if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &path_count, paths.data(), &mode_count, modes.data(), nullptr) == ERROR_SUCCESS) {
            paths.resize(path_count);
            for (const auto& path : paths) {
                DISPLAYCONFIG_SOURCE_DEVICE_NAME src_name{};
                src_name.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
                src_name.header.size = sizeof(src_name);
                src_name.header.adapterId = path.sourceInfo.adapterId;
                src_name.header.id = path.sourceInfo.id;
                if (DisplayConfigGetDeviceInfo(&src_name.header) == ERROR_SUCCESS &&
                    wcscmp(src_name.viewGdiDeviceName, data.gdi_name.c_str()) == 0) {
                    DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO color_info{};
                    color_info.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO;
                    color_info.header.size = sizeof(color_info);
                    color_info.header.adapterId = path.targetInfo.adapterId;
                    color_info.header.id = path.targetInfo.id;
                    if (DisplayConfigGetDeviceInfo(&color_info.header) == ERROR_SUCCESS) {
                        return (color_info.value & 0x2) != 0; // advancedColorEnabled bit (bit 1)
                    }
                }
            }
        }
    }
    return false;
}

bool is_in_cas() noexcept {
    try {
        if (item_browser::view().open) return true;
        if (multiplayer::is_cas_environment_active()) return true;
    } catch (...) {}
    return false;
}

} // namespace dingosdk::splitscreen
