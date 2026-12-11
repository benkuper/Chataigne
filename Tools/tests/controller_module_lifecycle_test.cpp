#include "MainIncludes.h"
#include "Module/ModuleIncludes.h"
#include "Module/modules/controller/joycon/JoyConModule.h"
#include <atomic>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <windows.h>
#include "Common/OSHelpers/WindowsUsbInput.h"
#undef main
class ControllerTestApplication : public OrganicApplication
{
public:
    ControllerTestApplication() : OrganicApplication("Controller lifecycle tests", false) {}
    void initialiseInternal(const String&) override {}
};
static void pump(int milliseconds)
{
    const auto end = Time::getMillisecondCounterHiRes() + milliseconds;
    do {
        MSG message;
        while (PeekMessage(&message, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&message); DispatchMessage(&message); }
        Thread::sleep(1);
    } while (Time::getMillisecondCounterHiRes() < end);
}

static void testGamepadPollingWithDeviceCountMismatch()
{
    struct PollProbe : Gamepad
    {
        explicit PollProbe(std::atomic<int>& ticks) : Gamepad(static_cast<SDL_Joystick*>(nullptr)), ticks(ticks) {}
        void update() override { ++ticks; }
        std::atomic<int>& ticks;
    };

    auto& manager = *InputSystemManager::getInstance();
    if (!manager.isInit) throw std::runtime_error("SDL gamepad input did not initialize");

    // Keep discovery from removing the probes or reconciling the two device counts.
    manager.stopTimer();
    const auto originalCount = manager.gamepads.size();
    const auto sdlCount = SDL_NumJoysticks();
    std::atomic<int> updates{ 0 };
    const ScopeGuard restore{ [&]
    {
        while (manager.gamepads.size() > originalCount) manager.gamepads.removeLast();
        manager.startTimerHz(1);
    } };

    do { manager.gamepads.add(new PollProbe(updates)); }
    while (manager.gamepads.size() <= sdlCount);

    const auto deadline = Time::getMillisecondCounterHiRes() + 500.0;
    while (updates.load() == 0 && Time::getMillisecondCounterHiRes() < deadline) Thread::sleep(5);
    if (updates.load() == 0) throw std::runtime_error("A device-count mismatch blocked gamepad polling");
}

static void testPhysicalInputSelection()
{
    KeyboardModule keyboard;
    MouseModule mouse;
    auto* keyboardDevice = dynamic_cast<EnumParameter*>(keyboard.moduleParams.getControllableByName("Input Device", true));
    auto* mouseDevice = dynamic_cast<EnumParameter*>(mouse.moduleParams.getControllableByName("Input Device", true));
    auto* keyboardCapture = dynamic_cast<BoolParameter*>(keyboard.moduleParams.getControllableByName("Capture Input", true));
    if (keyboardDevice == nullptr || mouseDevice == nullptr || keyboardCapture == nullptr)
        throw std::runtime_error("Physical input settings are missing");
    if (keyboardDevice->getValueKey() != "Any" || mouseDevice->getValueKey() != "Any")
        throw std::runtime_error("Existing modules must default to Any input");

    keyboard.keyChanged(VK_KEY_A, true);
    mouse.mouseButtonChanged(0, true);
    if (!keyboard.keyMap[VK_KEY_A]->boolValue() || !mouse.leftButtonDown->boolValue())
        throw std::runtime_error("Any input did not use the original event path");

    auto selectDisconnected = [](EnumParameter& parameter, const String& id)
    {
        var data(new DynamicObject());
        data.getDynamicObject()->setProperty("value", "Disconnected test device");
        data.getDynamicObject()->setProperty("deviceId", id);
        parameter.loadJSONDataInternal(data);
    };
    selectDisconnected(*keyboardDevice, "test:keyboard");
    selectDisconnected(*mouseDevice, "test:mouse");
    pump(40);

    keyboard.keyChanged(VK_KEY_A, true);
    mouse.mouseButtonChanged(0, true);
    if (keyboard.keyMap[VK_KEY_A]->boolValue() || mouse.leftButtonDown->boolValue())
        throw std::runtime_error("A disconnected selection accepted OS-wide input or kept stale state");
    if (keyboardCapture->enabled)
        throw std::runtime_error("Windows exposed capture for a disconnected device");

    KeyboardModule restoredKeyboard;
    auto* restoredDevice = dynamic_cast<EnumParameter*>(restoredKeyboard.moduleParams.getControllableByName("Input Device", true));
    restoredKeyboard.loadJSONData(keyboard.getJSONData());
    pump(40);
    if (restoredDevice == nullptr || restoredDevice->getValueData().toString() != "test:keyboard")
        throw std::runtime_error("A disconnected device selection was lost during save and load");

    keyboardDevice->setValueWithKey("Any");
    mouseDevice->setValueWithKey("Any");
    pump(40);
    keyboard.keyChanged(VK_KEY_A, true);
    mouse.mouseButtonChanged(0, true);
    if (!keyboard.keyMap[VK_KEY_A]->boolValue() || !mouse.leftButtonDown->boolValue())
        throw std::runtime_error("Switching back to Any did not restore the original event path");
}

static void testCaptureAvailability()
{
    KeyboardModule keyboard;
    MouseModule mouse;
    auto check = [](Module& module)
    {
        auto* device = dynamic_cast<EnumParameter*>(module.moduleParams.getControllableByName("Input Device", true));
        auto* capture = dynamic_cast<BoolParameter*>(module.moduleParams.getControllableByName("Capture Input", true));
        if (device == nullptr || capture == nullptr || capture->enabled)
            throw std::runtime_error("Capture must be unavailable with Any input");

        pump(40);
        for (const auto& label : device->getAllKeys())
        {
            if (label == "Any") continue;
            device->setValueWithKey(label);
            pump(30);
            const auto path = device->getValueData().toString().fromFirstOccurrenceOf(":", false, false);
            if (windowsUsbInput::parentUsbInstance(path).isEmpty() && capture->enabled)
                throw std::runtime_error("An input without a USB device exposed system-wide capture");
        }
    };
    check(keyboard);
    check(mouse);
}

static void testUsbPresenterEndpoint()
{
    using namespace windowsUsbInput;
    const String receiver = "USB\\VID_046D&PID_C540\\receiver";
    const String spotlight = "usb\\vid_046d&pid_c53e\\receiver";
    const String unifying = "USB\\VID_046D&PID_C52B\\receiver";
    // One boot keyboard, one boot mouse, and one non-boot HID interface.
    const Bytes config{
        9, 2, 84, 0, 3, 1, 0, 0xa0, 49,
        9, 4, 0, 0, 1, 3, 1, 1, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, 59, 0, 7, 5, 0x81, 3, 8, 0, 8,
        9, 4, 1, 0, 1, 3, 1, 2, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, 148, 0, 7, 5, 0x82, 3, 8, 0, 2,
        9, 4, 2, 0, 1, 3, 0, 0, 0, 9, 0x21, 0x11, 1, 0, 1, 0x22, 98, 0, 7, 5, 0x83, 3, 32, 0, 2
    };

    for (const auto& presenter : { receiver, spotlight })
    {
        const auto keyboard = findBootInputEndpoint(config, true, presenter);
        if (keyboard.interfaceNumber != 0 || keyboard.address != 1 || keyboard.packetSize != 8
            || findBootInputEndpoint(config, false, presenter).address != 0)
            throw std::runtime_error("Presenter capture did not select only the boot keyboard endpoint");
    }
    if (findBootInputEndpoint(config, true, unifying).address != 0 || findBootInputEndpoint(config, false, unifying).address != 0
        || isPresenterReceiver("USB\\VID_046D&PID_C540&MI_00\\interface"))
        throw std::runtime_error("The presenter exception matched a shared receiver or a USB interface instead of its parent");

    auto ambiguous = config;
    ambiguous[9 + 25 + 7] = 1; // The second boot interface reports a keyboard too.
    if (findBootInputEndpoint(ambiguous, true, receiver).address != 0)
        throw std::runtime_error("Presenter capture accepted an ambiguous boot keyboard interface");

    Bytes dedicated(config.begin(), config.begin() + 34);
    dedicated[2] = 34;
    dedicated[4] = 1;
    if (findBootInputEndpoint(dedicated, true, "USB\\VID_1234&PID_5678\\keyboard").address != 1)
        throw std::runtime_error("Dedicated boot keyboard capture no longer works");
    std::copy(config.begin() + 34, config.begin() + 59, dedicated.begin() + 9);
    const auto mouse = findBootInputEndpoint(dedicated, false, "USB\\VID_1234&PID_5678\\mouse");
    if (mouse.address != 2 || mouse.reportLength != 148)
        throw std::runtime_error("Dedicated boot mouse capture no longer works");
}

static void testUsbInputReports()
{
    using namespace windowsUsbInput;
    std::vector<Event> events;
    auto receive = [&](const Event& event) { events.push_back(event); };
    BootKeyboard keyboard;
    keyboard.read({ 8, 0, 0x41, 0, 0, 0, 0, 0 }, receive);
    keyboard.read({ 8, 0, 1, 1, 1, 1, 1, 1 }, receive);
    keyboard.read({ 0, 0, 0, 0, 0, 0, 0, 0 }, receive);
    if (events.size() != 4 || events[0].code != VK_F8 || events[1].code != VK_LWIN
        || !events[0].pressed || !events[1].pressed || events[2].pressed || events[3].pressed)
        throw std::runtime_error("USB keyboard report decoding lost F8 or Windows key transitions");

    events.clear();
    MouseReport mouse;
    // Five buttons, three padding bits, signed relative X/Y and vertical wheel, with a report ID.
    const Bytes descriptor{ 0x85, 0x01, 0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00, 0x25, 0x01,
        0x75, 0x01, 0x95, 0x05, 0x81, 0x02, 0x75, 0x03, 0x95, 0x01, 0x81, 0x01,
        0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x09, 0x38, 0x15, 0x81, 0x25, 0x7f,
        0x75, 0x08, 0x95, 0x03, 0x81, 0x06 };
    if (!mouse.parse(descriptor)) throw std::runtime_error("USB mouse fixture did not parse");
    mouse.read({ 2, 0x10, 0xfe, 2, 0xff }, receive);
    mouse.read({ 1, 0x10, 0xfe, 2, 0xff }, receive);
    mouse.read({ 1, 0, 0, 0, 0 }, receive);
    if (events.size() != 4 || events[0].kind != Event::button || events[0].code != 4 || !events[0].pressed
        || events[1].kind != Event::wheel || events[1].delta != -1
        || events[2].kind != Event::move || events[2].position != Point<float>(-2, 2)
        || events[3].kind != Event::button || events[3].pressed)
        throw std::runtime_error("USB mouse report decoding lost a button, wheel or movement event");
}

int main()
{
    ScopedJuceInitialiser_GUI gui;
    ControllerTestApplication app;
    app.engine.reset(new ChataigneEngine());
    testGamepadPollingWithDeviceCountMismatch();
    testCaptureAvailability();
    testUsbPresenterEndpoint();
    testUsbInputReports();
    testPhysicalInputSelection();
    for (int iteration = 0; iteration < 40; ++iteration)
    {
        auto first = std::make_unique<JoyConModule>();
        auto second = std::make_unique<JoyConModule>();
        auto wii = std::make_unique<WiimoteModule>();
        auto wii2 = std::make_unique<WiimoteModule>();
        wii2->deviceID->setValue(4);
        first->reconnectControllers->trigger();
        first->reconnectControllers->trigger();
        pump(5);
        first.reset();
        second->reconnectControllers->trigger();
        wii->smoothing->setValue(.8f);
        second->enabled->setValue(false);
        pump(5);
        if (WiimoteManager::getInstance()->getState(-1).connected || WiimoteManager::getInstance()->getState(4).connected)
            throw std::runtime_error("Invalid Wii Remote selection returned connected state");
        wii.reset(); wii2.reset(); second.reset();
        // Exercise destruction while the worker is still starting/discovering.
        WiimoteManager::deleteInstance();
        pump(2);
    }
    app.engine.reset();
    std::cout << "Controller lifecycle and keyboard/mouse input selection tests passed\n";
}
