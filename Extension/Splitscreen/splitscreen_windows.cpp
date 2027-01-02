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
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <format>
#include <vector>
#include <Windows.h>

namespace dingosdk::splitscreen::detail {
namespace {

LRESULT CALLBACK banner_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_DESTROY) return 0;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATEANDEAT;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT r{};
        GetClientRect(hwnd, &r);
        HBRUSH bg = CreateSolidBrush(RGB(15, 17, 23));
        FillRect(hdc, &r, bg);
        DeleteObject(bg);

        SetBkMode(hdc, TRANSPARENT);
        const auto slot_val = static_cast<std::uint32_t>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        const std::uint32_t player_num = (slot_val >= 1 && slot_val <= 3) ? (slot_val + 1) : 2;
        COLORREF player_color = RGB(0, 210, 255);
        if (player_num == 2) player_color = RGB(255, 153, 0);
        else if (player_num == 3) player_color = RGB(0, 255, 102);
        else if (player_num == 4) player_color = RGB(255, 0, 170);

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
        DrawTextW(hdc, L"Initializing secondary instance and local loopback session...", -1, &sub_rect, DT_CENTER | DT_SINGLELINE);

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

LRESULT CALLBACK identify_wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_CLOSE) {
        DestroyWindow(hwnd);
        return 0;
    }
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATEANDEAT;
    if (msg == WM_LBUTTONDOWN || msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN) return 0;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT r{};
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
        header_rect.top = 38;
        header_rect.bottom = 114;
        DrawTextW(hdc, header.c_str(), -1, &header_rect, DT_CENTER | DT_SINGLELINE | DT_VCENTER);

        SetTextColor(hdc, RGB(235, 240, 248));
        HFONT sub_font = CreateFontW(24, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Arial");
        SelectObject(hdc, sub_font);

        RECT sub_rect = r;
        sub_rect.top = 128;
        sub_rect.bottom = 176;
        DrawTextW(hdc, title_buf, -1, &sub_rect, DT_CENTER | DT_SINGLELINE | DT_VCENTER);

        SelectObject(hdc, old_font);
        DeleteObject(big_font);
        DeleteObject(sub_font);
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
    const auto& c = ctx();
    for (HWND b : c.banner_windows) {
        if (hwnd == b) return true;
    }
    wchar_t class_name[64]{};
    if (GetClassNameW(hwnd, class_name, 64) > 0 &&
        (wcscmp(class_name, L"ReSkateMonitorIdentify") == 0 ||
         wcscmp(class_name, L"ReSkateSplitscreenBanner") == 0)) {
        return true;
    }
    return false;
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
            nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (banner_slot) {
            SetWindowLongPtrW(banner_slot, GWLP_USERDATA, static_cast<LONG_PTR>(slot));
        }
    }
    if (banner_slot) {
        SetWindowPos(banner_slot, HWND_TOPMOST,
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
    }
}

void destroy_loading_banner(ServiceContext& c) noexcept {
    for (std::uint32_t s = 1; s <= 3; ++s) {
        destroy_loading_banner_for_slot(c, s);
    }
}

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
        constexpr int card_h = 220;
        for (std::size_t i = 0; i < cnt; ++i) {
            const auto& r = rects[i];
            const auto& info = infos[i];
            const int x = r.left + ((r.right - r.left) - card_w) / 2;
            const int y = r.top + ((r.bottom - r.top) - card_h) / 2;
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

    struct EnumData { DWORD target_pid; HWND result_hwnd; } data{GetCurrentProcessId(), nullptr};
    EnumWindows([](HWND hwnd, LPARAM lparam) -> BOOL {
        auto* d = reinterpret_cast<EnumData*>(lparam);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == d->target_pid && IsWindowVisible(hwnd)) {
            wchar_t class_name[256]{};
            GetClassNameW(hwnd, class_name, 256);
            if (wcscmp(class_name, L"ReSkateSplitscreenBanner") == 0 ||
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

HWND find_child_process_window(DWORD child_pid) noexcept {
    if (!child_pid) return nullptr;
    auto& c = ctx();
    {
        std::lock_guard lock(c.mutex);
        DWORD wnd_pid = 0;
        for (const auto& g : c.guests) {
            if (g.window && IsWindow(g.window)) {
                GetWindowThreadProcessId(g.window, &wnd_pid);
                if (wnd_pid == child_pid) return g.window;
            }
        }
    }

    struct EnumData { DWORD target_pid; HWND result_hwnd; } data{child_pid, nullptr};
    EnumWindows([](HWND hwnd, LPARAM lparam) -> BOOL {
        auto* d = reinterpret_cast<EnumData*>(lparam);
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        if (pid == d->target_pid) {
            wchar_t class_name[256]{};
            GetClassNameW(hwnd, class_name, 256);
            if (wcscmp(class_name, L"ReSkateSplitscreenBanner") == 0 ||
                wcscmp(class_name, L"ReSkateMonitorIdentify") == 0) return TRUE;
            const bool visible = IsWindowVisible(hwnd) != FALSE;
            if (wcscmp(class_name, L"Skate") == 0 && visible) {
                d->result_hwnd = hwnd;
                return FALSE;
            }
            RECT r{};
            GetClientRect(hwnd, &r);
            if (visible && (r.right - r.left > 200) && (r.bottom - r.top > 200)) {
                d->result_hwnd = hwnd;
                return FALSE;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&data));

    if (data.result_hwnd) {
        std::lock_guard lock(c.mutex);
        for (auto& g : c.guests) {
            if (g.pid == child_pid) {
                g.window = data.result_hwnd;
                break;
            }
        }
    }
    return data.result_hwnd;
}

std::vector<RECT> enumerate_monitors() noexcept {
    struct Capture {
        RECT rects[16]{};
        std::size_t count{};
    } cap;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hmon, HDC, LPRECT lprc, LPARAM dwData) -> BOOL {
        auto* out = reinterpret_cast<Capture*>(dwData);
        if (out->count >= std::size(out->rects)) return FALSE;
        MONITORINFO mi{sizeof(MONITORINFO)};
        if (GetMonitorInfoW(hmon, &mi)) out->rects[out->count++] = mi.rcMonitor;
        else if (lprc) out->rects[out->count++] = *lprc;
        return TRUE;
    }, reinterpret_cast<LPARAM>(&cap));
    try {
        return std::vector<RECT>(cap.rects, cap.rects + cap.count);
    } catch (...) {
        return {};
    }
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
    DWORD wnd_pid = 0;
    GetWindowThreadProcessId(hwnd, &wnd_pid);
    const bool cross_process = (wnd_pid != 0 && wnd_pid != GetCurrentProcessId());
    if (IsZoomed(hwnd)) {
        if (cross_process) ShowWindowAsync(hwnd, SW_RESTORE);
        else ShowWindow(hwnd, SW_RESTORE);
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
            SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED | SWP_NOACTIVATE |
            (cross_process ? SWP_ASYNCWINDOWPOS : 0u));
    }
}

void tile_windows_edge_to_edge(ServiceContext& c) noexcept {
    if (!c.host_window || !IsWindow(c.host_window) || is_aux_splitscreen_window(c.host_window)) {
        c.host_window = get_effective_game_window();
    }
    if (!c.host_window) return;

    if (!c.original_placement_saved) {
        GetWindowRect(c.host_window, &c.original_host_rect);
        c.original_host_style = GetWindowLongPtrW(c.host_window, GWL_STYLE);
        c.original_host_ex_style = GetWindowLongPtrW(c.host_window, GWL_EXSTYLE);
        c.original_placement_saved = true;
    }

    make_borderless(c.host_window);
    const auto monitors = enumerate_monitors();
    bool active_slots[4]{true, false, false, false};
    for (std::size_t i = 0; i < 3; ++i) {
        active_slots[i + 1] = (c.guests[i].pid != 0 || c.guests[i].is_spawning.load(std::memory_order_relaxed));
    }
    const auto assigned_vps = compute_assigned_viewports_win32(
        monitors, active_slots, c.player_monitors.data(), c.layout, c.monitor_layouts.data());

    if (const auto* vp0 = find_viewport_for_slot(assigned_vps, 0)) {
        c.host_monitor_index = static_cast<std::uint32_t>(vp0->monitor_idx);
        c.player_monitors[0] = static_cast<std::uint32_t>(vp0->monitor_idx);
        const int host_w = vp0->global_rect.right - vp0->global_rect.left;
        const int host_h = vp0->global_rect.bottom - vp0->global_rect.top;
        RECT rgn_box{};
        if (GetWindowRgnBox(c.host_window, &rgn_box) != ERROR) {
            SetWindowRgn(c.host_window, nullptr, TRUE);
        }
        SetWindowPos(c.host_window, HWND_TOPMOST,
            vp0->global_rect.left, vp0->global_rect.top, host_w, host_h,
            SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if (host_w > 0 && host_h > 0 && (host_w != c.last_applied_host_w || host_h != c.last_applied_host_h)) {
            c.last_applied_host_w = host_w;
            c.last_applied_host_h = host_h;
            (void)lua_startup::apply_runtime_display_resolution(
                static_cast<unsigned>(host_w), static_cast<unsigned>(host_h));
        }
    }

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
            if (const HWND guest_hwnd = find_child_process_window(c.guests[i].pid)) {
                c.guests[i].window = guest_hwnd;
                destroy_loading_banner_for_slot(c, slot);
                make_borderless(guest_hwnd);
                SetWindowPos(guest_hwnd, HWND_TOPMOST,
                    vpk->global_rect.left, vpk->global_rect.top,
                    vpk->global_rect.right - vpk->global_rect.left,
                    vpk->global_rect.bottom - vpk->global_rect.top,
                    SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_ASYNCWINDOWPOS);
            } else {
                create_loading_banner_window(c, vpk->local_rect, mon_left, mon_top, slot);
            }
        } else if (c.guests[i].is_spawning.load(std::memory_order_relaxed)) {
            create_loading_banner_window(c, vpk->local_rect, mon_left, mon_top, slot);
        }
    }

    const auto fg_fn = original_get_foreground_window.load(std::memory_order_acquire);
    const HWND real_fg = fg_fn ? fg_fn() : GetForegroundWindow();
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
        for (std::size_t i = 0; i < 4; ++i) {
            c.ipc_state->player_monitors[i] = c.player_monitors[i];
        }
        ++c.ipc_state->sequence;
    }

    c.windows_tiled = true;
    sync_atomics(c);
}

void ensure_splitscreen_z_order(ServiceContext& c) noexcept {
    if (!c.windows_tiled || !c.host_window || !IsWindow(c.host_window)) return;
    const HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    const HWND sec_tray = FindWindowW(L"Shell_SecondaryTrayWnd", nullptr);

    std::vector<HWND> active_windows;
    active_windows.reserve(4);
    active_windows.push_back(c.host_window);
    for (std::size_t i = 0; i < 3; ++i) {
        if (c.guests[i].window && IsWindow(c.guests[i].window)) active_windows.push_back(c.guests[i].window);
        else if (c.banner_windows[i] && IsWindow(c.banner_windows[i])) active_windows.push_back(c.banner_windows[i]);
    }

    const auto above_taskbars = [&](HWND hwnd) noexcept -> bool {
        if (!hwnd || !IsWindow(hwnd)) return true;
        if ((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) == 0) return false;
        for (HWND cur = GetWindow(hwnd, GW_HWNDPREV); cur != nullptr; cur = GetWindow(cur, GW_HWNDPREV)) {
            if ((tray && cur == tray) || (sec_tray && cur == sec_tray)) return false;
        }
        return true;
    };

    bool z_ok = true;
    for (HWND hwnd : active_windows) {
        if (!above_taskbars(hwnd)) { z_ok = false; break; }
    }
    if (!z_ok) {
        const DWORD self_pid = GetCurrentProcessId();
        for (HWND hwnd : active_windows) {
            if (hwnd && IsWindow(hwnd)) {
                DWORD wnd_pid = 0;
                GetWindowThreadProcessId(hwnd, &wnd_pid);
                const UINT async_flag = (wnd_pid != 0 && wnd_pid != self_pid) ? SWP_ASYNCWINDOWPOS : 0u;
                SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW | async_flag);
            }
        }
    }
}

void restore_host_window(ServiceContext& c) noexcept {
    destroy_loading_banner(c);
    for (auto& g : c.guests) g.window = nullptr;
    c.last_applied_host_w = 0;
    c.last_applied_host_h = 0;
    if (!c.host_window) c.host_window = find_current_process_window();
    if (c.host_window && c.original_placement_saved) {
        if (c.original_host_style != 0) SetWindowLongPtrW(c.host_window, GWL_STYLE, c.original_host_style);
        if (c.original_host_ex_style != 0) SetWindowLongPtrW(c.host_window, GWL_EXSTYLE, c.original_host_ex_style);
        RECT rgn_box{};
        if (GetWindowRgnBox(c.host_window, &rgn_box) != ERROR) SetWindowRgn(c.host_window, nullptr, TRUE);
        RECT target_rect = c.original_host_rect;
        if ((target_rect.right - target_rect.left) < 640 || (target_rect.bottom - target_rect.top) < 480) {
            const HMONITOR mon = MonitorFromWindow(c.host_window, MONITOR_DEFAULTTOPRIMARY);
            MONITORINFO mi{sizeof(MONITORINFO)};
            if (GetMonitorInfoW(mon, &mi)) target_rect = mi.rcMonitor;
        }
        const HWND insert_after = (c.original_host_ex_style & WS_EX_TOPMOST) ? HWND_TOPMOST : HWND_NOTOPMOST;
        const int w = target_rect.right - target_rect.left;
        const int h = target_rect.bottom - target_rect.top;
        SetWindowPos(c.host_window, insert_after, target_rect.left, target_rect.top, w, h, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        RedrawWindow(c.host_window, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME);
        if (w > 0 && h > 0) {
            (void)lua_startup::apply_runtime_display_resolution(static_cast<unsigned>(w), static_cast<unsigned>(h));
        }
        if (c.original_host_style & WS_MAXIMIZE) ShowWindow(c.host_window, SW_MAXIMIZE);

        c.original_placement_saved = false;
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

    // Explicitly reclaim OS foreground/active/focus state after restoring so Host immediately
    // regains audio and controller input without requiring a manual click.
    if (c.host_window && IsWindow(c.host_window)) {
        const auto fg_fn = original_get_foreground_window.load(std::memory_order_acquire);
        const HWND real_fg = fg_fn ? fg_fn() : GetForegroundWindow();
        const DWORD self_tid = GetCurrentThreadId();
        const DWORD fg_tid = (real_fg && real_fg != c.host_window) ? GetWindowThreadProcessId(real_fg, nullptr) : 0;
        const bool attached = (fg_tid != 0 && fg_tid != self_tid) &&
            (AttachThreadInput(self_tid, fg_tid, TRUE) != FALSE);
        ShowWindow(c.host_window, (c.original_host_style & WS_MAXIMIZE) ? SW_MAXIMIZE : SW_SHOW);
        BringWindowToTop(c.host_window);
        SetForegroundWindow(c.host_window);
        SetActiveWindow(c.host_window);
        SetFocus(c.host_window);
        if (attached) AttachThreadInput(self_tid, fg_tid, FALSE);
        PostMessageW(c.host_window, WM_ACTIVATEAPP, TRUE, 0);
        PostMessageW(c.host_window, WM_ACTIVATE, WA_ACTIVE, 0);
    }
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
    if (HWND proc_wnd = find_current_process_window(); proc_wnd && !is_aux_splitscreen_window(proc_wnd)) {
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
    UINT32 path_count = 0, mode_count = 0;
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
    struct Entry {
        MONITORINFOEXW info{};
        RECT fallback{};
        bool has_info{};
    };
    struct Capture {
        Entry entries[16]{};
        std::size_t count{};
    } cap;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hmon, HDC, LPRECT lprc, LPARAM dwData) -> BOOL {
        auto* out = reinterpret_cast<Capture*>(dwData);
        if (out->count >= std::size(out->entries)) return FALSE;
        auto& e = out->entries[out->count++];
        e.info.cbSize = sizeof(MONITORINFOEXW);
        if (GetMonitorInfoW(hmon, &e.info)) {
            e.has_info = true;
        } else if (lprc) {
            e.fallback = *lprc;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&cap));
    try {
        std::vector<MonitorInfo> list;
        list.reserve(cap.count);
        for (std::size_t i = 0; i < cap.count; ++i) {
            const auto& e = cap.entries[i];
            MonitorInfo info{};
            info.index = i;
            if (e.has_info) {
                info.width = static_cast<std::uint32_t>(e.info.rcMonitor.right - e.info.rcMonitor.left);
                info.height = static_cast<std::uint32_t>(e.info.rcMonitor.bottom - e.info.rcMonitor.top);
                info.is_primary = (e.info.dwFlags & MONITORINFOF_PRIMARY) != 0;
                info.name = resolve_friendly_monitor_name(e.info.szDevice);
            } else {
                info.width = static_cast<std::uint32_t>(e.fallback.right - e.fallback.left);
                info.height = static_cast<std::uint32_t>(e.fallback.bottom - e.fallback.top);
                info.name = "Generic Display";
            }
            list.push_back(std::move(info));
        }
        return list;
    } catch (...) {
        return {};
    }
}

void identify_monitors() noexcept {
    detail::ctx().pending_identify_monitors.store(true, std::memory_order_relaxed);
}

std::uint32_t get_primary_monitor() noexcept {
    const auto list = get_monitors_info();
    for (const auto& m : list) {
        if (m.is_primary) return static_cast<std::uint32_t>(m.index);
    }
    return static_cast<std::uint32_t>(detail::get_window_monitor_index(detail::ctx().host_window));
}

bool is_in_cas() noexcept {
    try {
        if (item_browser::view().open) return true;
        if (multiplayer::is_cas_environment_active()) return true;
    } catch (...) {}
    return false;
}

} // namespace dingosdk::splitscreen
