// rt_devices.cpp - MKOD runtime: input devices (MarkK 1.0.4).
//
// XInput is loaded at run time (xinput1_4.dll, then xinput1_3.dll and
// xinput9_1_0.dll) with LoadLibraryW/GetProcAddress: a program that never
// touches a gamepad has no dependency on the DLL, and a machine without XInput
// still runs the program (xinput_available() is then false).
//
// Return conventions: 1 = success, 0 = not connected / not supported.
#include <windows.h>

#include <cstdint>
#include <string>
#include <vector>

namespace {

// The XInput ABI, declared locally: the DLL is optional, so no import library
// and no <XInput.h> (which pulls in the static import) is used.
struct XInputGamepad {
    uint16_t buttons;
    uint8_t leftTrigger;
    uint8_t rightTrigger;
    int16_t thumbLX;
    int16_t thumbLY;
    int16_t thumbRX;
    int16_t thumbRY;
};

struct XInputState {
    uint32_t packetNumber;
    XInputGamepad gamepad;
};

struct XInputVibration {
    uint16_t leftMotorSpeed;
    uint16_t rightMotorSpeed;
};

struct XInputCapabilities {
    uint8_t type;
    uint8_t subType;
    uint16_t flags;
    XInputGamepad gamepad;
    XInputVibration vibration;
};

struct XInputBatteryInformation {
    uint8_t batteryType;
    uint8_t batteryLevel;
};

using XInputGetStateFn = uint32_t (*)(uint32_t, XInputState*);
using XInputSetStateFn = uint32_t (*)(uint32_t, XInputVibration*);
using XInputGetCapabilitiesFn = uint32_t (*)(uint32_t, uint32_t, XInputCapabilities*);
using XInputGetBatteryInformationFn = uint32_t (*)(uint32_t, uint8_t, XInputBatteryInformation*);

struct XInputApi {
    bool tried = false;
    HMODULE module = nullptr;
    XInputGetStateFn getState = nullptr;
    XInputSetStateFn setState = nullptr;
    XInputGetCapabilitiesFn getCapabilities = nullptr;
    XInputGetBatteryInformationFn getBattery = nullptr;
};

XInputApi& api() {
    static XInputApi value;
    return value;
}

void loadXInput() {
    XInputApi& x = api();
    if (x.tried) return;
    x.tried = true;
    const wchar_t* const names[] = {L"xinput1_4.dll", L"xinput1_3.dll", L"xinput9_1_0.dll"};
    for (const wchar_t* name : names) {
        HMODULE module = LoadLibraryW(name);
        if (module == nullptr) continue;
        x.getState = reinterpret_cast<XInputGetStateFn>(
            reinterpret_cast<void*>(GetProcAddress(module, "XInputGetState")));
        x.setState = reinterpret_cast<XInputSetStateFn>(
            reinterpret_cast<void*>(GetProcAddress(module, "XInputSetState")));
        x.getCapabilities = reinterpret_cast<XInputGetCapabilitiesFn>(
            reinterpret_cast<void*>(GetProcAddress(module, "XInputGetCapabilities")));
        x.getBattery = reinterpret_cast<XInputGetBatteryInformationFn>(
            reinterpret_cast<void*>(GetProcAddress(module, "XInputGetBatteryInformation")));
        if (x.getState != nullptr) {
            x.module = module;
            return;
        }
        // The DLL loaded but has no XInputGetState: forget it and try the next.
        x.setState = nullptr;
        x.getCapabilities = nullptr;
        x.getBattery = nullptr;
        FreeLibrary(module);
    }
}

bool validIndex(int32_t index) { return index >= 0 && index < 4; }

std::vector<int32_t>& valuesOf(void* out) {
    return *static_cast<std::vector<int32_t>*>(out);
}

}  // namespace

extern "C" {

// True when an XInput DLL with XInputGetState was loaded.
int32_t mk_dev_xinput_available() {
    loadXInput();
    return api().getState != nullptr ? 1 : 0;
}

// True when controller `index` (0-3) is connected.
int32_t mk_dev_gamepad_connected(int32_t index) {
    if (!validIndex(index)) return 0;
    loadXInput();
    XInputApi& x = api();
    if (x.getState == nullptr) return 0;
    XInputState state{};
    return x.getState(static_cast<uint32_t>(index), &state) == 0 ? 1 : 0;
}


// Reads the sticks/triggers/buttons of controller `index` into 9 integers:
// buttons, leftTrigger, rightTrigger, thumbLX, thumbLY, thumbRX, thumbRY,
// packetNumber, connected. Returns 1 when the device is connected, 0 otherwise
// (the vector is then cleared).
int32_t mk_dev_gamepad_read(int32_t index, void* outValues) {
    if (outValues == nullptr) return 0;
    auto& values = valuesOf(outValues);
    values.clear();
    if (!validIndex(index)) return 0;
    loadXInput();
    XInputApi& x = api();
    if (x.getState == nullptr) return 0;
    XInputState state{};
    if (x.getState(static_cast<uint32_t>(index), &state) != 0) return 0;
    values.push_back(static_cast<int32_t>(state.gamepad.buttons));
    values.push_back(static_cast<int32_t>(state.gamepad.leftTrigger));
    values.push_back(static_cast<int32_t>(state.gamepad.rightTrigger));
    values.push_back(static_cast<int32_t>(state.gamepad.thumbLX));
    values.push_back(static_cast<int32_t>(state.gamepad.thumbLY));
    values.push_back(static_cast<int32_t>(state.gamepad.thumbRX));
    values.push_back(static_cast<int32_t>(state.gamepad.thumbRY));
    values.push_back(static_cast<int32_t>(state.packetNumber));
    values.push_back(1);
    return 1;
}

// Sets both rumble motors of controller `index` (0-65535 each, clamped).
int32_t mk_dev_gamepad_vibrate(int32_t index, int32_t left, int32_t right) {
    if (!validIndex(index)) return 0;
    loadXInput();
    XInputApi& x = api();
    if (x.setState == nullptr) return 0;
    XInputVibration vibration{};
    vibration.leftMotorSpeed = static_cast<uint16_t>(left < 0 ? 0 : (left > 65535 ? 65535 : left));
    vibration.rightMotorSpeed = static_cast<uint16_t>(right < 0 ? 0 : (right > 65535 ? 65535 : right));
    return x.setState(static_cast<uint32_t>(index), &vibration) == 0 ? 1 : 0;
}

// Battery level of controller `index`: 0 empty, 1 low, 2 medium, 3 full.
// Returns 0 and leaves the out parameter untouched when the level cannot be
// read (device not connected, older XInput without battery support).
int32_t mk_dev_gamepad_battery(int32_t index, void* outLevel) {
    if (outLevel == nullptr) return 0;
    if (!validIndex(index)) return 0;
    loadXInput();
    XInputApi& x = api();
    if (x.getBattery == nullptr) return 0;
    XInputBatteryInformation battery{};
    if (x.getBattery(static_cast<uint32_t>(index), 0 /* BATTERY_DEVTYPE_GAMEPAD */, &battery) != 0)
        return 0;
    *static_cast<int32_t*>(outLevel) = static_cast<int32_t>(battery.batteryLevel);
    return 1;
}

// One diagnostics line for controller `index`, e.g.
// "controller 0: connected, wired, battery full, buttons=0x1000".
// Returns 1 when the controller is connected, 0 otherwise (the text is "").
int32_t mk_dev_gamepad_info(int32_t index, void* outText) {
    if (outText == nullptr) return 0;
    auto& text = *static_cast<std::string*>(outText);
    text.clear();
    if (!validIndex(index)) return 0;
    loadXInput();
    XInputApi& x = api();
    if (x.getState == nullptr) return 0;
    XInputState state{};
    if (x.getState(static_cast<uint32_t>(index), &state) != 0) return 0;
    std::string line = "controller " + std::to_string(index) + ": connected";
    if (x.getBattery != nullptr) {
        XInputBatteryInformation battery{};
        if (x.getBattery(static_cast<uint32_t>(index), 0, &battery) == 0) {
            const char* type = "unknown";
            if (battery.batteryType == 0) type = "disconnected";
            else if (battery.batteryType == 1) type = "wired";
            else if (battery.batteryType == 2) type = "alkaline";
            else if (battery.batteryType == 3) type = "nimh";
            const char* level = "unknown";
            if (battery.batteryLevel == 0) level = "empty";
            else if (battery.batteryLevel == 1) level = "low";
            else if (battery.batteryLevel == 2) level = "medium";
            else if (battery.batteryLevel == 3) level = "full";
            line += ", ";
            line += type;
            line += ", battery ";
            line += level;
        }
    }
    const char* digits = "0123456789abcdef";
    const uint32_t buttons = state.gamepad.buttons & 0xFFFFu;
    std::string hex;
    bool started = false;
    for (int shift = 12; shift >= 0; shift -= 4) {
        const int digit = static_cast<int>((buttons >> shift) & 0xFu);
        if (digit != 0 || started || shift == 0) {
            hex += digits[digit];
            started = true;
        }
    }
    line += ", buttons=0x";
    line += hex;
    text = line;
    return 1;
}

}  // extern "C"
