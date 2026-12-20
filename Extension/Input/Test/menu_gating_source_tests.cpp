#include <Windows.h>
#include <Xinput.h>
#include <array>
#ifdef NDEBUG
#undef NDEBUG
#endif
#include <cassert>
#include <cstdint>
#include <cstring>

namespace {
ULONGLONG fixture_now = 1000;
ULONGLONG WINAPI fixture_tick_count() noexcept { return fixture_now; }
bool overlay_owns{};
bool fixture_script{};
bool fixture_countdown{};
WORD fixture_pad_key = VK_PAD_START;
WORD fixture_pad_flags = XINPUT_KEYSTROKE_KEYDOWN;
USHORT fixture_raw_key = VK_ESCAPE;
// Whether install works at all, the one function it refuses then, and what goes on in the game before each one.
bool fixture_hooks{};
void* fixture_refused{};
void (*fixture_meanwhile)(){};
}
#define GetTickCount64 fixture_tick_count
#define DINGOSDK_INPUT_SOURCE_TEST
#include "Extension/UI/Overlay/input_capture.cpp"
#undef DINGOSDK_INPUT_SOURCE_TEST
#undef GetTickCount64

namespace dingosdk::native_input_source {
PublicationScope::PublicationScope(bool) noexcept {}
PublicationScope::~PublicationScope() {}
bool publication_held() noexcept { return false; }
bool publication_needed() noexcept { return false; }
std::uint64_t publication_revision() noexcept { return 1; }
void publication_changed() noexcept {}
Poll::~Poll() {}
void begin(bool, std::uint32_t, Poll&) noexcept {}
std::uint32_t finish_capture(Poll&, std::uint32_t, bool, std::uint32_t, const input_lease::Pad&,
    std::uint32_t returned_result, bool, std::uint32_t, const input_lease::Pad&,
    std::uint64_t, void*, PublishReport, bool) noexcept { return returned_result; }
}
namespace dingosdk::overlay::detail {
thread_local unsigned overlay_input_access{};
State& state() { static auto* value = new State; return *value; }
bool owns_menu_cursor(const State&) { return overlay_owns; }
bool interactive_visible(const State&) { return false; }
// (Nothing is patched: a hook that is in place calls the function itself.)
bool install(Hook& hook, void* target, void*) {
    if (fixture_meanwhile) fixture_meanwhile();
    if (!fixture_hooks || !target || target == fixture_refused) return false;
    hook = {target, target};
    return true;
}
}
namespace dingosdk::throwdowns::kit {
Match match() noexcept { Match value; value.input_lock = fixture_countdown; return value; }
}
namespace dingosdk::overlay {
// The stand-in pad of the character room's walk and reskate.room.turn: RB alone.
bool scripted_pad(DWORD, XINPUT_STATE& output, bool* sdk_written) noexcept {
    if (sdk_written) *sdk_written = fixture_script;
    if (!fixture_script) return false;
    output.Gamepad = {};
    output.Gamepad.wButtons = XINPUT_GAMEPAD_RIGHT_SHOULDER;
    return true;
}
bool held_stick(int&, SHORT&) noexcept { return false; }
bool scripted_pad_active() noexcept { return fixture_script; }
// The same script as a native PlayStation read gets it, and its stand-in answering as a connected pad.
bool scripted_buttons(WORD& buttons) noexcept {
    if (!fixture_script) return false;
    buttons = XINPUT_GAMEPAD_RIGHT_SHOULDER;
    return true;
}
bool stand_in_connected() noexcept { return fixture_script; }
}
namespace dingosdk::multiplayer {
bool native_throwdown_gameplay_input_allowed() noexcept { return true; }
}
namespace dingosdk::logging {
bool enabled(Level) noexcept { return false; }
void write(Level, Context, Channel, std::string_view) noexcept {}
void write(Level, Channel, std::string_view) noexcept {}
void printf(Level, Channel, const char*, ...) noexcept {}
}
namespace dingosdk::splitscreen {
bool is_guest() noexcept { return false; }
bool is_verbose_logging() noexcept { return false; }
bool is_unfocused_render_enabled() noexcept { return false; }
bool is_pad_active() noexcept { return false; }
bool remap_pad_slot(DWORD query_user, DWORD& physical_user) noexcept { physical_user = query_user; return true; }
bool read_shared_xinput_state(DWORD, void*, DWORD&) noexcept { return false; }
bool read_shared_xinput_capabilities(DWORD, void*, DWORD&) noexcept { return false; }
void log_xinput_poll(const char*, DWORD, DWORD, DWORD, const void*) noexcept {}
}

namespace {
using namespace dingosdk;
namespace capture = dingosdk::overlay::detail;
namespace menu = dingosdk::native_menu_observation;

HRESULT STDMETHODCALLTYPE fake_state(void*, DWORD size, LPVOID data) {
    std::memset(data, 0, size);
    if (size == 256) {
        auto* keys = static_cast<std::uint8_t*>(data);
        keys[DIK_R] = keys[DIK_ESCAPE] = 0x80;
    } else if (size == sizeof(DIJOYSTATE)) {
        auto* pad = static_cast<DIJOYSTATE*>(data);
        pad->lX = 1234;
        pad->rgbButtons[0] = pad->rgbButtons[7] = 0x80;
    }
    return DI_OK;
}
DWORD WINAPI fake_keystroke(DWORD, DWORD, PXINPUT_KEYSTROKE output) {
    *output = {};
    output->VirtualKey = fixture_pad_key;
    output->Flags = fixture_pad_flags;
    return ERROR_SUCCESS;
}
DWORD WINAPI fake_xinput(DWORD, XINPUT_STATE* output) {
    *output = {};
    output->dwPacketNumber = 7;
    output->Gamepad.wButtons = XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_A;
    return ERROR_SUCCESS;
}
SHORT WINAPI fake_key(int) { return static_cast<SHORT>(0x8000); }
BOOL WINAPI fake_keyboard(PBYTE keys) {
    std::memset(keys, 0, 256);
    keys[VK_ESCAPE] = keys['R'] = 0x80;
    return TRUE;
}
UINT WINAPI fake_raw_data(HRAWINPUT, UINT, LPVOID data, PUINT size, UINT) {
    if (!data) return 0;
    auto* packet = static_cast<RAWINPUT*>(data);
    *packet = {};
    packet->header.dwType = RIM_TYPEKEYBOARD;
    packet->header.dwSize = sizeof(RAWINPUT);
    packet->data.keyboard.VKey = fixture_raw_key;
    packet->data.keyboard.Message = WM_KEYDOWN;
    *size = sizeof(RAWINPUT);
    return sizeof(RAWINPUT);
}
void observe(menu::State state) { menu::publish(state, fixture_now); }
void keyboard_lane(void* device) {
    std::array<std::uint8_t, 256> keys{};
    capture::captured_device_state<0>(device, 256, keys.data());
    const bool open = menu::known_open(fixture_now);
    assert((keys[DIK_R] != 0) == open);
    assert(keys[DIK_ESCAPE] == 0x80);
    assert(capture::key_hidden('R') == !open);
    assert(!capture::key_hidden(VK_ESCAPE));
    assert((capture::gameplay_hidden_buttons() != 0) == !open);
}
void state_cases(void* device) {
    overlay::hide_game_buttons(0xffff);
    overlay::hold_game_buttons(0xffff);
    assert((capture::mode_hidden_buttons.load() & input::menu_button) == 0);
    assert((capture::mode_held_buttons.load() & input::menu_button) == 0);
    const std::array<std::uint8_t, 2> hidden{'R', VK_ESCAPE};
    overlay::hide_game_keys(hidden);
    observe(menu::State::closed); keyboard_lane(device);
    observe(menu::State::open); keyboard_lane(device);
    observe(menu::State::unknown); keyboard_lane(device);
    observe(menu::State::closed); fixture_now += 101; keyboard_lane(device);
    overlay::hide_game_keys({});
    overlay::hide_game_buttons(0);
    overlay::hold_game_buttons(0);
    capture::input_hooks().formats[device].keyboard = false;
    overlay::hide_game_keys(hidden);
    observe(menu::State::closed);
    std::array<std::uint8_t, 256> untyped{};
    capture::captured_device_state<0>(device, 256, untyped.data());
    // A 256-byte state whose format was not seen to be a keyboard's is read as before: hidden keys go.
    assert(untyped[DIK_R] == 0 && untyped[DIK_ESCAPE] == 0x80);
    overlay::hide_game_keys({});
    capture::input_hooks().formats[device].keyboard = true;
}
void directinput_capture(void* device) {
    std::array<std::uint8_t, 256> keys{};
    observe(menu::State::closed);
    overlay::pause_game_input(true);
    capture::captured_device_state<0>(device, 256, keys.data());
    assert(keys[DIK_R] == 0 && keys[DIK_ESCAPE] == 0x80);
    observe(menu::State::open);
    capture::captured_device_state<0>(device, 256, keys.data());
    assert(keys[DIK_R] == 0x80 && keys[DIK_ESCAPE] == 0x80);
    observe(menu::State::unknown);
    capture::captured_device_state<0>(device, 256, keys.data());
    assert(keys[DIK_R] == 0 && keys[DIK_ESCAPE] == 0x80);
    // The free camera and a pause empty a pad's whole state, as before: which of its buttons is
    // Start is not known here, so none is let through.
    capture::state().freecam_controller_active.store(true);
    DIJOYSTATE pad{};
    capture::captured_device_state<0>(device, sizeof(pad), &pad);
    assert(pad.rgbButtons[0] == 0 && pad.rgbButtons[7] == 0 && pad.lX == 32767);
    capture::state().freecam_controller_active.store(false);
    // So is a 256-byte state that was not seen to be a keyboard's, its Escape included.
    capture::input_hooks().formats[device].keyboard = false;
    capture::captured_device_state<0>(device, 256, keys.data());
    assert(keys[DIK_R] == 0 && keys[DIK_ESCAPE] == 0);
    capture::input_hooks().formats[device].keyboard = true;
    // The challenge panel keeps Escape for itself, also while a plugin has paused the input.
    overlay::capture_challenge_menu_input(true, false, false);
    capture::captured_device_state<0>(device, 256, keys.data());
    assert(keys[DIK_R] == 0 && keys[DIK_ESCAPE] == 0);
    assert(capture::captured_async_key(VK_ESCAPE) == 0);
    XINPUT_STATE xbox{};
    assert(capture::captured_xinput<0>(0, &xbox) == ERROR_SUCCESS && xbox.Gamepad.wButtons == 0);
    overlay::capture_challenge_menu_input(false, false, false);
    assert(capture::captured_xinput<0>(0, &xbox) == ERROR_SUCCESS && xbox.Gamepad.wButtons == XINPUT_GAMEPAD_START);
    overlay::pause_game_input(false);
}
void polled_lanes() {
    observe(menu::State::closed);
    overlay::hide_game_buttons(0xffff);
    const std::array<std::uint8_t, 2> hidden{'R', VK_ESCAPE};
    overlay::hide_game_keys(hidden);
    fixture_pad_key = VK_PAD_START;
    XINPUT_KEYSTROKE stroke{};
    assert(capture::captured_keystroke<0>(0, 0, &stroke) == ERROR_SUCCESS && stroke.VirtualKey == VK_PAD_START);
    fixture_pad_key = VK_PAD_A;
    assert(capture::captured_keystroke<0>(0, 0, &stroke) == ERROR_EMPTY);
    assert(capture::captured_async_key(VK_ESCAPE) != 0 && capture::captured_key(VK_ESCAPE) != 0);
    assert(capture::captured_async_key('R') == 0 && capture::captured_key('R') == 0);
    std::array<BYTE, 256> keys{};
    assert(capture::captured_keyboard(keys.data()) && keys[VK_ESCAPE] == 0x80 && keys['R'] == 0);
    observe(menu::State::open);
    assert(capture::captured_keystroke<0>(0, 0, &stroke) == ERROR_SUCCESS && stroke.VirtualKey == VK_PAD_A);
    assert(capture::captured_async_key('R') != 0);
    assert(capture::captured_keyboard(keys.data()) && keys['R'] == 0x80);
    observe(menu::State::unknown);
    assert(capture::captured_keystroke<0>(0, 0, &stroke) == ERROR_EMPTY);
    assert(capture::captured_async_key('R') == 0);
    observe(menu::State::closed); fixture_now += 101;
    assert(capture::captured_keystroke<0>(0, 0, &stroke) == ERROR_EMPTY);
    assert(capture::captured_async_key('R') == 0);
    overlay::hide_game_buttons(0);
    overlay::hide_game_keys({});
}
void xinput_lanes() {
    const auto copies = capture::passive_copy_calls.load();
    XINPUT_STATE idle_xbox{}, idle_front{};
    assert(capture::captured_xinput<0>(0, &idle_xbox) == ERROR_SUCCESS);
    assert(capture::captured_front<0>(0, &idle_front) == ERROR_SUCCESS);
    assert(capture::passive_copy_calls.load() == copies);
    overlay::hide_game_buttons(XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_A);
    const auto verify = [&](menu::State state, std::uint64_t age, bool hide_a) {
        menu::publish(state, fixture_now - age);
        XINPUT_STATE xbox{}, steam{};
        assert(capture::captured_xinput<0>(0, &xbox) == ERROR_SUCCESS);
        assert(capture::captured_front<0>(0, &steam) == ERROR_SUCCESS);
        for (const auto& packet : {xbox, steam}) {
            assert((packet.Gamepad.wButtons & XINPUT_GAMEPAD_START) != 0);
            assert(((packet.Gamepad.wButtons & XINPUT_GAMEPAD_A) == 0) == hide_a);
        }
    };
    verify(menu::State::closed, 0, true);
    verify(menu::State::open, 0, false);
    verify(menu::State::unknown, 0, true);
    verify(menu::State::closed, 101, true);
    overlay::hide_game_buttons(0);
    observe(menu::State::closed);
    overlay::pause_game_input(true);
    XINPUT_STATE xbox{}, steam{};
    assert(capture::captured_xinput<0>(0, &xbox) == ERROR_SUCCESS);
    assert(capture::captured_front<0>(0, &steam) == ERROR_SUCCESS);
    assert(xbox.Gamepad.wButtons == XINPUT_GAMEPAD_START && steam.Gamepad.wButtons == XINPUT_GAMEPAD_START);
    overlay::pause_game_input(false);
    // The character room's walk and reskate.room.turn drive the game's menu with a stand-in pad: the
    // game gets it with the menu open as with it closed or unknown.
    fixture_script = true;
    for (const auto state : {menu::State::open, menu::State::closed, menu::State::unknown}) {
        observe(state);
        XINPUT_STATE walk{}, front{};
        assert(capture::captured_xinput<0>(0, &walk) == ERROR_SUCCESS && walk.Gamepad.wButtons == XINPUT_GAMEPAD_RIGHT_SHOULDER);
        assert(capture::captured_front<0>(0, &front) == ERROR_SUCCESS && front.Gamepad.wButtons == XINPUT_GAMEPAD_RIGHT_SHOULDER);
    }
    fixture_script = false;
}
// A button the gamepad filter lets go of (a plugin's chord keeping Start): its keystrokes are not the game's either, and a
// capture that passes Start does not pass it.
bool filter_drops_start{};
void filter_lanes() {
    observe(menu::State::closed);
    DingoSDKOverlaySetGamepadFilter([](unsigned, overlay::GamepadValues& pad) noexcept {
        if (filter_drops_start) pad.buttons = static_cast<std::uint16_t>(pad.buttons & ~XINPUT_GAMEPAD_START);
    });
    fixture_pad_key = VK_PAD_START;
    XINPUT_KEYSTROKE stroke{};
    filter_drops_start = false;
    assert(capture::captured_keystroke<0>(0, 0, &stroke) == ERROR_SUCCESS && stroke.VirtualKey == VK_PAD_START);
    filter_drops_start = true;
    assert(capture::captured_keystroke<0>(0, 0, &stroke) == ERROR_EMPTY);
    // (Its repeats and its letting go go with the press, though the filter lets the button through by then.)
    filter_drops_start = false;
    fixture_pad_flags = XINPUT_KEYSTROKE_KEYDOWN | XINPUT_KEYSTROKE_REPEAT;
    assert(capture::captured_keystroke<0>(0, 0, &stroke) == ERROR_EMPTY);
    fixture_pad_flags = XINPUT_KEYSTROKE_KEYUP;
    assert(capture::captured_keystroke<0>(0, 0, &stroke) == ERROR_EMPTY);
    assert(capture::captured_keystroke<0>(0, 0, &stroke) == ERROR_SUCCESS); // (a second letting go: the game's)
    fixture_pad_flags = XINPUT_KEYSTROKE_KEYDOWN;
    filter_drops_start = true;
    overlay::pause_game_input(true);
    XINPUT_STATE xbox{}, steam{};
    assert(capture::captured_xinput<0>(0, &xbox) == ERROR_SUCCESS && xbox.Gamepad.wButtons == 0);
    assert(capture::captured_front<0>(0, &steam) == ERROR_SUCCESS && steam.Gamepad.wButtons == 0);
    filter_drops_start = false;
    assert(capture::captured_xinput<0>(0, &xbox) == ERROR_SUCCESS && xbox.Gamepad.wButtons == XINPUT_GAMEPAD_START);
    overlay::pause_game_input(false);
    DingoSDKOverlaySetGamepadFilter(nullptr);
}
void countdown_without_tick() {
    fixture_countdown = true;
    assert(capture::trusted_polled_capture());
    fixture_countdown = false;
    XINPUT_STATE output{};
    assert(capture::captured_xinput<0>(0, &output) == ERROR_SUCCESS);
    assert(output.Gamepad.wButtons == (XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_A));
    assert(!capture::trusted_polled_capture());
}
void raw_lane() {
    const std::array<std::uint8_t, 2> hidden{'R', VK_ESCAPE};
    overlay::hide_game_keys(hidden);
    RAWINPUT packet{};
    UINT size = sizeof(packet);
    fixture_raw_key = VK_ESCAPE;
    observe(menu::State::closed);
    assert(capture::captured_raw_data(nullptr, RID_INPUT, &packet, &size, sizeof(RAWINPUTHEADER)) == sizeof(packet));
    assert(packet.data.keyboard.VKey == VK_ESCAPE);
    fixture_raw_key = 'R';
    assert(capture::captured_raw_data(nullptr, RID_INPUT, &packet, &size, sizeof(RAWINPUTHEADER)) == UINT(-1));
    observe(menu::State::open);
    assert(capture::captured_raw_data(nullptr, RID_INPUT, &packet, &size, sizeof(RAWINPUTHEADER)) == sizeof(packet));
    assert(packet.data.keyboard.VKey == 'R');
    observe(menu::State::unknown);
    assert(capture::captured_raw_data(nullptr, RID_INPUT, &packet, &size, sizeof(RAWINPUTHEADER)) == UINT(-1));
    observe(menu::State::open); fixture_now += 101;
    assert(capture::captured_raw_data(nullptr, RID_INPUT, &packet, &size, sizeof(RAWINPUTHEADER)) == UINT(-1));
    fixture_raw_key = VK_ESCAPE;
    observe(menu::State::closed);
    overlay::pause_game_input(true);
    assert(capture::captured_raw_data(nullptr, RID_INPUT, &packet, &size, sizeof(RAWINPUTHEADER)) == sizeof(packet));
    assert(packet.data.keyboard.VKey == VK_ESCAPE);
    overlay::pause_game_input(false);
    overlay::hide_game_keys({});
}
void hid_options() {
    fixture_now += 1;
    observe(menu::State::closed);
    overlay::pause_game_input(true);
    std::array<std::uint8_t, 64> report{1, 128, 128, 128, 128, 8, 0x20, 0, 0, 0};
    capture::InputCaptureHooks::HidRead read{nullptr, report.data(), static_cast<DWORD>(report.size()), PlayStationPad::dualshock4};
    capture::neutral_hid(read, static_cast<DWORD>(report.size()));
    const auto parsed = parse_playstation_report(PlayStationPad::dualshock4, false, report.data(), report.size());
    assert(parsed && parsed->buttons == input::menu_button);
    overlay::pause_game_input(false);
    overlay::hide_game_buttons(input::menu_button | XINPUT_GAMEPAD_A);
    for (const auto state : {menu::State::closed, menu::State::open, menu::State::unknown, menu::State::closed}) {
        auto buttons = report;
        buttons[5] = 0x28; // Cross and released D-pad.
        observe(state);
        capture::hide_hid_buttons({nullptr, buttons.data(), static_cast<DWORD>(buttons.size()), PlayStationPad::dualshock4},
            static_cast<DWORD>(buttons.size()));
        const auto read_back = parse_playstation_report(PlayStationPad::dualshock4, false, buttons.data(), buttons.size());
        assert(read_back && (read_back->buttons & input::menu_button));
        assert(((read_back->buttons & XINPUT_GAMEPAD_A) != 0) == (state == menu::State::open));
    }
    observe(menu::State::closed); fixture_now += 101;
    auto stale = report;
    stale[5] = 0x28;
    capture::hide_hid_buttons({nullptr, stale.data(), static_cast<DWORD>(stale.size()), PlayStationPad::dualshock4},
        static_cast<DWORD>(stale.size()));
    const auto stale_pad = parse_playstation_report(PlayStationPad::dualshock4, false, stale.data(), stale.size());
    assert(stale_pad && (stale_pad->buttons & XINPUT_GAMEPAD_A) == 0 && (stale_pad->buttons & input::menu_button));
    overlay::hide_game_buttons(0);
}

BOOLEAN __stdcall fake_attributes(HANDLE, PHIDD_ATTRIBUTES attributes) {
    attributes->VendorID = 0x054c; // a DualShock 4
    attributes->ProductID = 0x09cc;
    return TRUE;
}
BOOL WINAPI fake_read_file(HANDLE, LPVOID buffer, DWORD size, LPDWORD bytes, LPOVERLAPPED) {
    const std::array<std::uint8_t, 64> report{1, 128, 128, 128, 128, 0x28}; // Cross
    assert(size == report.size());
    std::memcpy(buffer, report.data(), report.size());
    *bytes = size;
    return TRUE;
}
BOOL WINAPI fake_pending_read(HANDLE, LPVOID, DWORD, LPDWORD, LPOVERLAPPED) {
    SetLastError(ERROR_IO_PENDING);
    return FALSE;
}
// A function that is missing from this Windows or Wine, or that cannot be hooked there, does not stop the start, and takes
// none of the others with it but those a PlayStation pad's reads are followed through: these go together.
void functions_that_cannot_be_hooked() {
    auto& h = capture::input_hooks();
    struct Function { capture::Hook* hook; const wchar_t* module; const char* name; bool pad; };
    const std::array functions{
        Function{&h.hid_attributes, L"hid.dll", "HidD_GetAttributes", true}, Function{&h.read_file, L"kernel32.dll", "ReadFile", true},
        Function{&h.overlapped, L"kernel32.dll", "GetOverlappedResult", true},
        Function{&h.overlapped_ex, L"kernel32.dll", "GetOverlappedResultEx", true},
        Function{&h.completion, L"kernel32.dll", "GetQueuedCompletionStatus", true},
        Function{&h.completion_ex, L"kernel32.dll", "GetQueuedCompletionStatusEx", true},
        Function{&h.close_handle, L"kernel32.dll", "CloseHandle", true},
        Function{&h.register_raw, L"user32.dll", "RegisterRawInputDevices", false},
        Function{&h.async_key, L"user32.dll", "GetAsyncKeyState", false}, Function{&h.key, L"user32.dll", "GetKeyState", false},
        Function{&h.keyboard, L"user32.dll", "GetKeyboardState", false}, Function{&h.raw_data, L"user32.dll", "GetRawInputData", false},
        Function{&h.raw_buffer, L"user32.dll", "GetRawInputBuffer", false}, Function{&h.capture, L"user32.dll", "SetCapture", false},
        Function{&h.release_capture, L"user32.dll", "ReleaseCapture", false}, Function{&h.cursor, L"user32.dll", "SetCursor", false},
        Function{&h.cursor_position, L"user32.dll", "GetCursorPos", false}, Function{&h.show_cursor, L"user32.dll", "ShowCursor", false},
        Function{&h.direct_create, L"dinput8.dll", "DirectInput8Create", false}};
    const auto address = [](const Function& function) {
        return reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(function.module), function.name));
    };
    const auto start = [&](void* refused) {
        for (const auto& function : functions) *function.hook = {};
        for (auto* family : {&h.xinput_state, &h.xinput_extended, &h.xinput_keystroke, &h.xinput_capabilities}) family->fill({});
        h.hid_off = capture::InputCaptureHooks{}.hid_off.load(); // as at start-up
        fixture_refused = refused;
        capture::install_input_capture();
    };
    fixture_hooks = true;
    start(nullptr);
    for (const auto& function : functions) assert(address(function) && function.hook->target == address(function));
    assert(!h.hid_off.load());
    for (const auto& refused : functions) {
        start(address(refused));
        assert(!refused.hook->target && refused.hook->original == address(refused)); // still called, directly
        for (const auto& function : functions)
            if (&function != &refused && !(refused.pad && function.pad)) assert(function.hook->target == address(function));
        assert(h.hid_off.load() == refused.pad);
    }
    if (const auto xinput = GetModuleHandleW(L"xinput1_4.dll")) {
        const auto refused = reinterpret_cast<void*>(GetProcAddress(xinput, "XInputGetState"));
        start(refused);
        assert(refused && !h.xinput_state[0].target && h.xinput_keystroke[0].target && h.direct_create.target && !h.hid_off.load());
    }
    // One that is not there at all.
    capture::Hook none;
    assert(!capture::install_input(none, GetModuleHandleW(L"user32.dll"), "NoSuchFunction", nullptr) && !none.target && !none.original);
    assert(!capture::install_input(none, nullptr, "ReadFile", nullptr) && !none.original);
    // While a menu holds the input, the game reads a pad at rest; with the end of a read or of a handle out of sight, the
    // pad as it is, and nothing is noted of it.
    observe(menu::State::closed);
    overlay::pause_game_input(true);
    const auto pad = reinterpret_cast<HANDLE>(std::uintptr_t{0x4321});
    for (const bool followed : {false, true}) {
        start(followed ? nullptr : address(functions[6]));
        h.hid_attributes.original = reinterpret_cast<void*>(&fake_attributes);
        h.read_file.original = reinterpret_cast<void*>(&fake_read_file);
        HIDD_ATTRIBUTES attributes{sizeof(attributes)};
        assert(capture::captured_hid_attributes(pad, &attributes));
        std::array<std::uint8_t, 64> report{};
        DWORD bytes{};
        assert(capture::captured_read_file(pad, report.data(), static_cast<DWORD>(report.size()), &bytes, nullptr) && bytes == report.size());
        const auto read = parse_playstation_report(PlayStationPad::dualshock4, false, report.data(), report.size());
        assert(read && ((read->buttons & XINPUT_GAMEPAD_A) != 0) == !followed);
        assert(h.hid_devices.empty() == !followed && h.hid_reads.empty());
    }
    // A pad that another thread asks for and reads while the seven are being hooked, of which the last cannot be: nothing is
    // left of it either.
    h.hid_devices.clear();
    h.hid_slots.clear();
    fixture_meanwhile = [] {
        auto& hooks = capture::input_hooks();
        hooks.hid_attributes.original = reinterpret_cast<void*>(&fake_attributes);
        hooks.read_file.original = reinterpret_cast<void*>(&fake_pending_read);
        const auto other = reinterpret_cast<HANDLE>(std::uintptr_t{0x8765});
        HIDD_ATTRIBUTES attributes{sizeof(attributes)};
        assert(capture::captured_hid_attributes(other, &attributes));
        static std::array<std::uint8_t, 64> report{};
        static OVERLAPPED request{};
        assert(!capture::captured_read_file(other, report.data(), static_cast<DWORD>(report.size()), nullptr, &request) &&
            GetLastError() == ERROR_IO_PENDING);
    };
    start(address(functions[6]));
    fixture_meanwhile = nullptr;
    assert(h.hid_off.load() && h.hid_devices.empty() && h.hid_slots.empty() && h.hid_reads.empty());
    overlay::pause_game_input(false);
    fixture_hooks = false;
}
}
int main() {
    auto* device = reinterpret_cast<void*>(std::uintptr_t{0x1234});
    capture::input_hooks().device_state[0].original = reinterpret_cast<void*>(&fake_state);
    capture::input_hooks().xinput_keystroke[0].original = reinterpret_cast<void*>(&fake_keystroke);
    capture::input_hooks().xinput_state[0].original = reinterpret_cast<void*>(&fake_xinput);
    capture::input_hooks().xinput_front[0].original = reinterpret_cast<void*>(&fake_xinput);
    capture::input_hooks().async_key.original = reinterpret_cast<void*>(&fake_key);
    capture::input_hooks().key.original = reinterpret_cast<void*>(&fake_key);
    capture::input_hooks().keyboard.original = reinterpret_cast<void*>(&fake_keyboard);
    capture::input_hooks().raw_data.original = reinterpret_cast<void*>(&fake_raw_data);
    capture::input_hooks().formats[device].size = 256;
    capture::input_hooks().formats[device].keyboard = true;
    state_cases(device);
    directinput_capture(device);
    polled_lanes();
    xinput_lanes();
    filter_lanes();
    countdown_without_tick();
    raw_lane();
    capture::input_hooks().formats.erase(device);
    hid_options();
    functions_that_cannot_be_hooked();
}
