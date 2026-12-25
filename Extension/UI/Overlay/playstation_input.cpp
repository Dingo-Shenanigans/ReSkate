#include "playstation_input.h"
#include "input_capture.h"
#include "Engine/Core/Log/logging.h"
#include <Windows.h>
#include <cfgmgr32.h>
#include <hidsdi.h>
#include <hidpi.h>
#include <algorithm>
#include <cwctype>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace dingosdk::overlay::detail {
// Here rather than in input_capture.cpp: this reader is also built on its own, without the
// rest of the overlay.
thread_local unsigned overlay_input_access = 0;
namespace {
struct Pad {
    std::wstring path;
    HANDLE file = INVALID_HANDLE_VALUE;
    HANDLE event = nullptr;
    OVERLAPPED overlapped{};
    std::vector<std::uint8_t> buffer;
    bool pending{}, bluetooth{};
    PlayStationPad kind{};
    std::optional<PlayStationGamepad> latest;
    ULONGLONG latest_time{};
    ~Pad() {
        if (file != INVALID_HANDLE_VALUE) {
            // The buffer must outlive any read the kernel still owns.
            if (pending) { CancelIoEx(file, &overlapped); DWORD ignored; GetOverlappedResult(file, &overlapped, &ignored, TRUE); }
            CloseHandle(file);
        }
        if (event) CloseHandle(event);
    }
};
struct Pads {
    std::mutex mutex;
    std::vector<std::wstring> known_paths;
    std::vector<std::unique_ptr<Pad>> pending_open;
    ULONGLONG next_scan{};
    unsigned generation{};
    // Readers set `wake` when a scan is due and `reader_wake` when new pads arrive.
    HANDLE wake{};
    HANDLE reader_wake{};
    bool reader_started{};

    struct SnapshotEntry {
        PlayStationPad kind{PlayStationPad::none};
        std::optional<PlayStationGamepad> latest;
        ULONGLONG latest_time{};
    };
    std::mutex snapshot_mutex;
    std::vector<SnapshotEntry> snapshot;
    unsigned snapshot_generation{};
};
Pads& pads() { static auto* value = new Pads; return *value; } // process lifetime; never torn down under the loader lock

std::vector<std::wstring> sony_hid_paths() {
    GUID hid{};
    HidD_GetHidGuid(&hid);
    std::vector<wchar_t> list;
    for (int attempt = 0; attempt < 4; ++attempt) {
        ULONG length{};
        if (CM_Get_Device_Interface_List_SizeW(&length, &hid, nullptr, CM_GET_DEVICE_INTERFACE_LIST_PRESENT) != CR_SUCCESS) return {};
        list.assign(length ? length : 1, L'\0');
        const auto result = CM_Get_Device_Interface_ListW(&hid, nullptr, list.data(), length, CM_GET_DEVICE_INTERFACE_LIST_PRESENT);
        if (result == CR_SUCCESS) break;
        if (result != CR_BUFFER_SMALL) return {};
        list.clear();
    }
    std::vector<std::wstring> paths;
    for (const wchar_t* entry = list.data(); entry && *entry; entry += wcslen(entry) + 1) {
        std::wstring lower(entry);
        std::transform(lower.begin(), lower.end(), lower.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        // USB: "vid_054c"; Bluetooth: "_vid&0002054c". Confirmed with HidD_GetAttributes on open.
        if (lower.find(L"054c") != std::wstring::npos) paths.emplace_back(entry);
    }
    return paths;
}

std::unique_ptr<Pad> open_pad(const std::wstring& path) {
    auto pad = std::make_unique<Pad>();
    pad->path = path;
    pad->file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
        OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (pad->file == INVALID_HANDLE_VALUE) return {}; // hidden, or held exclusively by DS4Windows and similar
    HIDD_ATTRIBUTES attributes{sizeof(attributes)};
    if (!HidD_GetAttributes(pad->file, &attributes)) return {};
    pad->kind = playstation_pad(attributes.VendorID, attributes.ProductID);
    if (pad->kind == PlayStationPad::none) return {};
    PHIDP_PREPARSED_DATA preparsed{};
    if (!HidD_GetPreparsedData(pad->file, &preparsed)) return {};
    HIDP_CAPS caps{};
    const bool caps_ready = HidP_GetCaps(preparsed, &caps) == HIDP_STATUS_SUCCESS;
    HidD_FreePreparsedData(preparsed);
    // The controller also exposes vendor collections; only the gamepad one carries input reports.
    if (!caps_ready || caps.UsagePage != 0x01 || caps.Usage != 0x05 || caps.InputReportByteLength < 10) return {};
    pad->bluetooth = playstation_bluetooth(caps.InputReportByteLength);
    pad->buffer.resize(caps.InputReportByteLength);
    pad->event = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!pad->event) return {};
    pad->overlapped.hEvent = pad->event;
    logging::printf(logging::Level::info, logging::Channel::input,
        "PlayStation controller opened: product=%04x %s report=%u",
        attributes.ProductID, pad->bluetooth ? "bluetooth" : "usb", caps.InputReportByteLength);
    return pad;
}

// Drains every queued report so the newest one wins. Returns false once the
// device is gone.
bool drain(Pad& pad) {
    OverlayInputAccess access; // This independent HID stream belongs to freecam/menu.
    for (int reports = 0; reports < 256; ++reports) {
        if (!pad.pending) {
            ResetEvent(pad.event);
            if (!ReadFile(pad.file, pad.buffer.data(), static_cast<DWORD>(pad.buffer.size()), nullptr, &pad.overlapped) &&
                GetLastError() != ERROR_IO_PENDING) return false;
            pad.pending = true;
        }
        DWORD size{};
        if (!GetOverlappedResult(pad.file, &pad.overlapped, &size, FALSE))
            return GetLastError() == ERROR_IO_INCOMPLETE;
        pad.pending = false;
        if (const auto parsed = parse_playstation_report(pad.kind, pad.bluetooth, pad.buffer.data(), size)) {
            pad.latest = parsed;
            pad.latest_time = GetTickCount64();
        }
    }
    return true;
}

// Opens the Sony pads that are not open yet. The enumeration and each open take
// milliseconds, so they run on the scanner thread without the lock: readers, the
// client tick among them, never wait for a scan.
void scan(Pads& p) {
    std::vector<std::wstring> known;
    {
        std::lock_guard lock(p.mutex);
        known = p.known_paths;
    }
    std::vector<std::unique_ptr<Pad>> found;
    for (const auto& path : sony_hid_paths()) {
        if (std::find(known.begin(), known.end(), path) != known.end()) continue;
        if (auto pad = open_pad(path)) found.push_back(std::move(pad));
    }
    if (found.empty()) return;
    HANDLE reader_wake{};
    {
        std::lock_guard lock(p.mutex);
        for (auto& pad : found) {
            if (std::find(p.known_paths.begin(), p.known_paths.end(), pad->path) != p.known_paths.end()) continue;
            p.known_paths.push_back(pad->path);
            p.pending_open.push_back(std::move(pad));
            ++p.generation;
        }
        reader_wake = p.reader_wake;
    }
    if (reader_wake) SetEvent(reader_wake);
}

DWORD WINAPI scanner(void* parameter) noexcept {
    auto& p = *static_cast<Pads*>(parameter);
    for (;;) {
        WaitForSingleObject(p.wake, INFINITE);
        try { scan(p); } catch (...) {}
    }
}

void publish_snapshot(Pads& p, const std::vector<std::unique_ptr<Pad>>& open, unsigned generation) {
    std::vector<Pads::SnapshotEntry> entries;
    entries.reserve(open.size());
    for (const auto& opened : open) entries.push_back({opened->kind, opened->latest, opened->latest_time});
    std::lock_guard lock(p.snapshot_mutex);
    p.snapshot = std::move(entries);
    p.snapshot_generation = generation;
}

DWORD WINAPI reader(void* parameter) noexcept {
    auto& p = *static_cast<Pads*>(parameter);
    std::vector<std::unique_ptr<Pad>> open;
    for (;;) {
        unsigned generation{};
        try {
            {
                std::lock_guard lock(p.mutex);
                for (auto& pad : p.pending_open) open.push_back(std::move(pad));
                p.pending_open.clear();
                generation = p.generation;
            }
            std::vector<std::wstring> disconnected;
            for (auto it = open.begin(); it != open.end();) {
                if (!drain(**it)) {
                    logging::write(logging::Level::info, logging::Channel::input, "PlayStation controller disconnected.");
                    disconnected.push_back((*it)->path);
                    it = open.erase(it);
                    continue;
                }
                ++it;
            }
            if (!disconnected.empty()) {
                std::lock_guard lock(p.mutex);
                for (const auto& path : disconnected)
                    std::erase(p.known_paths, path);
                generation = ++p.generation;
            }
            publish_snapshot(p, open, generation);
        } catch (...) {}
        if (open.empty()) {
            WaitForSingleObject(p.reader_wake, INFINITE);
            continue;
        }
        std::vector<HANDLE> handles;
        handles.reserve(std::min<std::size_t>(open.size() + 1, MAXIMUM_WAIT_OBJECTS));
        handles.push_back(p.reader_wake);
        for (const auto& pad : open) {
            if (handles.size() >= MAXIMUM_WAIT_OBJECTS) break;
            if (pad->event) handles.push_back(pad->event);
        }
        WaitForMultipleObjects(static_cast<DWORD>(handles.size()), handles.data(), FALSE, 50);
    }
}
}

PlayStationSample read_playstation_pads() {
    auto& p = pads();
    {
        std::lock_guard lock(p.mutex);
        const auto scan_now = GetTickCount64();
        if (!p.reader_started) {
            if (!p.reader_wake) p.reader_wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (p.reader_wake) {
                const auto thread = CreateThread(nullptr, 0, reader, &p, 0, nullptr);
                if (thread) {
                    CloseHandle(thread);
                    p.reader_started = true;
                }
            }
        }
        if (scan_now >= p.next_scan) {
            // Hot-plug: look for new pads every few seconds while someone reads them.
            // Enumeration is one configuration-manager call; opening happens only for
            // Sony paths. Both run on the scanner thread, started by the first read.
            p.next_scan = scan_now + 3000;
            if (!p.wake) {
                p.wake = CreateEventW(nullptr, FALSE, FALSE, nullptr);
                const auto thread = p.wake ? CreateThread(nullptr, 0, scanner, &p, 0, nullptr) : nullptr;
                if (thread) CloseHandle(thread);
                else if (p.wake) {
                    CloseHandle(p.wake); // tried again at the next scan
                    p.wake = nullptr;
                }
            }
            if (p.wake) SetEvent(p.wake);
        }
    }
    PlayStationSample sample;
    std::lock_guard lock(p.snapshot_mutex);
    const auto now = GetTickCount64();
    for (const auto& pad : p.snapshot) {
        sample.present = true;
        if (sample.style == ControllerStyle::xbox)
            sample.style = pad.kind == PlayStationPad::dualsense ? ControllerStyle::dualsense : ControllerStyle::dualshock4;
        // Pads stream continuously; silence means asleep or out of range.
        const auto age = now >= pad.latest_time ? now - pad.latest_time : 0;
        if (pad.latest && age < 1000) {
            sample.available = true;
            sample.pad.buttons |= pad.latest->buttons;
            sample.pad.left_trigger = std::max(sample.pad.left_trigger, pad.latest->left_trigger);
            sample.pad.right_trigger = std::max(sample.pad.right_trigger, pad.latest->right_trigger);
            // First responsive pad drives the sticks.
            if (!sample.pad.left_x && !sample.pad.left_y) { sample.pad.left_x = pad.latest->left_x; sample.pad.left_y = pad.latest->left_y; }
            if (!sample.pad.right_x && !sample.pad.right_y) { sample.pad.right_x = pad.latest->right_x; sample.pad.right_y = pad.latest->right_y; }
        }
    }
    sample.generation = p.snapshot_generation;
    return sample;
}
}
