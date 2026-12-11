/*
  ==============================================================================

	KeyboardHooker.cpp
	Created: 29 Sep 2021 11:19:23am
	Author:  bkupe

  ==============================================================================
*/

#if JUCE_WINDOWS
#include "WindowsUsbInput.h"
#include <hidsdi.h>
#include <setupapi.h>
#include <mutex>
#include <thread>
#elif JUCE_MAC
// Match MouseMacFunctions.h because the unity source already imports juce::Point.
#define Point MacQuickDrawPoint
#include <IOKit/IOKitLib.h>
#include <IOKit/hid/IOHIDLib.h>
#undef Point
#elif JUCE_LINUX
#include <fcntl.h>
#include <linux/input.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace
{
	using InputEvent = KeyboardMouseInput::Event;
	constexpr auto anyInput = "Any";

	class PhysicalInputParameter : public EnumParameter
	{
	public:
		explicit PhysicalInputParameter(const String& description)
			: EnumParameter("Input Device", description)
		{
			addOption(anyInput, "");
		}

		var getJSONDataInternal() override
		{
			auto data = EnumParameter::getJSONDataInternal();
			data.getDynamicObject()->setProperty("deviceId", getValueData());
			return data;
		}

		void loadJSONDataInternal(var data) override
		{
			auto id = data.getProperty("deviceId", "").toString();
			if (id.isNotEmpty())
			{
				auto label = data.getProperty("value", "Disconnected Device").toString();
				bool found = false;
				for (auto& key : getAllKeys())
				{
					if (getEntryForKey(key)->value.toString() != id) continue;
					label = key;
					found = true;
					break;
				}
				if (!found)
				{
					if (getAllKeys().contains(label)) label += " [" + String::toHexString(id.hashCode64()).getLastCharacters(8) + "]";
					addOption(label, id, false);
				}
				data = data.clone();
				data.getDynamicObject()->setProperty("value", label);
			}
			EnumParameter::loadJSONDataInternal(data);
		}
	};
}

struct PhysicalInputDevice
{
	String id, label;
	int revision = 0;
	bool keyboard = false, mouse = false;
	bool captured = false;
	bool captureRequested = false;
	String openError, captureError;
#if JUCE_WINDOWS
	HANDLE handle = nullptr;
	String usbInstance;
	std::unique_ptr<windowsUsbInput::Capture> usbCapture;
#elif JUCE_MAC
	IOHIDDeviceRef handle = nullptr;
	IOHIDQueueRef queue = nullptr;
	uint64_t serviceId = 0;
	Point<float> absolutePosition;
	bool hasAbsoluteX = false, hasAbsoluteY = false;
#elif JUCE_LINUX
	String path;
	ino_t inode = 0;
	int fd = -1;
	bool highResWheel = false, highResHWheel = false;
	bool droppingEvents = false;
	input_absinfo absX{}, absY{};
	Point<float> relativeMotion;
	bool absoluteMoved = false;
#endif

	void close()
	{
#if JUCE_WINDOWS
		if (usbCapture != nullptr) usbCapture->stop();
#elif JUCE_MAC
		if (queue != nullptr)
		{
			IOHIDQueueStop(queue);
			CFRelease(queue);
			queue = nullptr;
			IOHIDDeviceClose(handle, kIOHIDOptionsTypeNone);
		}
		hasAbsoluteX = hasAbsoluteY = false;
#elif JUCE_LINUX
		if (fd >= 0)
		{
			::close(fd);
			fd = -1;
		}
		droppingEvents = false;
		relativeMotion = {};
		absoluteMoved = false;
#endif
		captured = false;
		captureRequested = false;
		openError.clear();
		captureError.clear();
	}

	~PhysicalInputDevice()
	{
		close();
#if JUCE_MAC
		if (handle != nullptr) CFRelease(handle);
#endif
	}
};

namespace
{
#if JUCE_WINDOWS
	String getInputInterfacePath(HDEVINFO infoSet, SP_DEVICE_INTERFACE_DATA& deviceInterface, SP_DEVINFO_DATA& info)
	{
		DWORD bytes = 0;
		SetupDiGetDeviceInterfaceDetailW(infoSet, &deviceInterface, nullptr, 0, &bytes, nullptr);
		if (bytes < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) return {};
		HeapBlock<SP_DEVICE_INTERFACE_DETAIL_DATA_W> detail;
		detail.malloc(1, bytes);
		detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
		info.cbSize = sizeof(info);
		if (!SetupDiGetDeviceInterfaceDetailW(infoSet, &deviceInterface, detail, bytes, nullptr, &info)) return {};
		return String(detail->DevicePath);
	}

	String getRawInputName(const String& path)
	{
		WCHAR name[256]{};
		auto hid = CreateFileW(path.toWideCharPointer(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
		if (hid != INVALID_HANDLE_VALUE)
		{
			if (!HidD_GetProductString(hid, name, sizeof(name))) name[0] = 0;
			CloseHandle(hid);
		}

		auto infoSet = SetupDiCreateDeviceInfoList(nullptr, nullptr);
		if (infoSet == INVALID_HANDLE_VALUE) return String(name);

		SP_DEVICE_INTERFACE_DATA deviceInterface{};
		deviceInterface.cbSize = sizeof(deviceInterface);
		if (SetupDiOpenDeviceInterfaceW(infoSet, path.toWideCharPointer(), 0, &deviceInterface))
		{
			SP_DEVINFO_DATA info{};
			if (getInputInterfacePath(infoSet, deviceInterface, info).isNotEmpty())
			{
				if (name[0] == 0)
				{
					for (auto property : { SPDRP_FRIENDLYNAME, SPDRP_DEVICEDESC })
					{
						if (SetupDiGetDeviceRegistryPropertyW(infoSet, &info, property, nullptr,
							reinterpret_cast<PBYTE>(name), sizeof(name), nullptr)) break;
						name[0] = 0;
					}
				}
			}
		}
		SetupDiDestroyDeviceInfoList(infoSet);
		return String(name);
	}

#elif JUCE_MAC
	String getHIDProperty(IOHIDDeviceRef device, CFStringRef key)
	{
		auto value = IOHIDDeviceGetProperty(device, key);
		if (value == nullptr) return {};
		if (CFGetTypeID(value) == CFStringGetTypeID()) return String::fromCFString(static_cast<CFStringRef>(value));
		if (CFGetTypeID(value) == CFNumberGetTypeID())
		{
			int64 number = 0;
			if (CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberSInt64Type, &number)) return String(number);
		}
		return {};
	}

	int hidKeyCode(uint32_t usage)
	{
		using Input = KeyboardMouseInput;
		if (usage >= 4 && usage <= 29) return 'A' + static_cast<int>(usage) - 4;
		if (usage >= 30 && usage <= 38) return '1' + static_cast<int>(usage) - 30;
		if (usage >= 58 && usage <= 69) return KeyPress::F1Key + static_cast<int>(usage) - 58;
		if (usage >= 104 && usage <= 115) return KeyPress::F13Key + static_cast<int>(usage) - 104;
		if (usage >= 89 && usage <= 97) return KeyPress::numberPad1 + static_cast<int>(usage) - 89;
		if (usage >= 224 && usage <= 231) return Input::leftControl + static_cast<int>(usage) - 224;
		switch (usage)
		{
		case 39: return '0';
		case 40: return KeyPress::returnKey;
		case 41: return KeyPress::escapeKey;
		case 42: return KeyPress::backspaceKey;
		case 43: return KeyPress::tabKey;
		case 44: return ' ';
		case 45: return '-';
		case 46: return '=';
		case 47: return '[';
		case 48: return ']';
		case 49: return 92; // backslash
		case 51: return ';';
		case 52: return 39; // apostrophe
		case 53: return 96; // grave accent
		case 54: return ',';
		case 55: return '.';
		case 56: return '/';
		case 73: return KeyPress::insertKey;
		case 74: return KeyPress::homeKey;
		case 75: return KeyPress::pageUpKey;
		case 76: return KeyPress::deleteKey;
		case 77: return KeyPress::endKey;
		case 78: return KeyPress::pageDownKey;
		case 79: return KeyPress::rightKey;
		case 80: return KeyPress::leftKey;
		case 81: return KeyPress::downKey;
		case 82: return KeyPress::upKey;
		case 84: return KeyPress::numberPadDivide;
		case 85: return KeyPress::numberPadMultiply;
		case 86: return KeyPress::numberPadSubtract;
		case 87: return KeyPress::numberPadAdd;
		case 88: return KeyPress::returnKey;
		case 98: return KeyPress::numberPad0;
		case 99: return KeyPress::numberPadDecimalPoint;
		case 100: return 92;
		default: return usage > 3 ? 0x21000 + static_cast<int>(usage) : 0;
		}
	}
#elif JUCE_LINUX
	template <size_t Size>
	bool hasInputBit(const unsigned long (&bits)[Size], int bit)
	{
		constexpr int wordBits = sizeof(unsigned long) * 8;
		return (bits[bit / wordBits] & (1ul << (bit % wordBits))) != 0;
	}

	int evdevKeyCode(int code)
	{
		using Input = KeyboardMouseInput;
		if (code >= KEY_Q && code <= KEY_P) return "QWERTYUIOP"[code - KEY_Q];
		if (code >= KEY_A && code <= KEY_L) return "ASDFGHJKL"[code - KEY_A];
		if (code >= KEY_Z && code <= KEY_M) return "ZXCVBNM"[code - KEY_Z];
		if (code >= KEY_1 && code <= KEY_9) return '1' + code - KEY_1;
		if (code >= KEY_F1 && code <= KEY_F10) return KeyPress::F1Key + code - KEY_F1;
		if (code >= KEY_F13 && code <= KEY_F24) return KeyPress::F13Key + code - KEY_F13;
		switch (code)
		{
		case KEY_0: return '0';
		case KEY_SPACE: return ' ';
		case KEY_MINUS: return '-';
		case KEY_EQUAL: return '=';
		case KEY_LEFTBRACE: return '[';
		case KEY_RIGHTBRACE: return ']';
		case KEY_BACKSLASH: case KEY_102ND: return 92;
		case KEY_SEMICOLON: return ';';
		case KEY_APOSTROPHE: return 39;
		case KEY_GRAVE: return 96;
		case KEY_COMMA: return ',';
		case KEY_DOT: return '.';
		case KEY_SLASH: return '/';
		case KEY_F11: return KeyPress::F11Key;
		case KEY_F12: return KeyPress::F12Key;
		case KEY_ENTER: case KEY_KPENTER: return KeyPress::returnKey;
		case KEY_ESC: return KeyPress::escapeKey;
		case KEY_BACKSPACE: return KeyPress::backspaceKey;
		case KEY_TAB: return KeyPress::tabKey;
		case KEY_INSERT: return KeyPress::insertKey;
		case KEY_HOME: return KeyPress::homeKey;
		case KEY_PAGEUP: return KeyPress::pageUpKey;
		case KEY_DELETE: return KeyPress::deleteKey;
		case KEY_END: return KeyPress::endKey;
		case KEY_PAGEDOWN: return KeyPress::pageDownKey;
		case KEY_RIGHT: return KeyPress::rightKey;
		case KEY_LEFT: return KeyPress::leftKey;
		case KEY_DOWN: return KeyPress::downKey;
		case KEY_UP: return KeyPress::upKey;
		case KEY_LEFTCTRL: return Input::leftControl;
		case KEY_LEFTSHIFT: return Input::leftShift;
		case KEY_LEFTALT: return Input::leftAlt;
		case KEY_LEFTMETA: return Input::leftCommand;
		case KEY_RIGHTCTRL: return Input::rightControl;
		case KEY_RIGHTSHIFT: return Input::rightShift;
		case KEY_RIGHTALT: return Input::rightAlt;
		case KEY_RIGHTMETA: return Input::rightCommand;
		default: return 0x21000 + code;
		}
	}
#endif
}

class KeyboardMouseDevices : private Timer
{
public:
	juce_DeclareSingleton(KeyboardMouseDevices, true);
	KeyboardMouseDevices();
	~KeyboardMouseDevices() override;

	void addInput(KeyboardMouseInput* input);
	void removeInput(KeyboardMouseInput* input);
#if JUCE_WINDOWS
	bool routesForegroundKeyboard() const;
#endif

private:
	void timerCallback() override;
	void updateSelection(KeyboardMouseInput& input);
	void refreshDevices();
	void addDevice(std::unique_ptr<PhysicalInputDevice> device, String name);
	void sendEvent(const PhysicalInputDevice& device, const InputEvent& event);
	void resetDevice(const PhysicalInputDevice& device);
	static bool ready();

	ListenerList<KeyboardMouseInput> inputs;
	std::vector<std::unique_ptr<PhysicalInputDevice>> devices;
	int revision = 0;
	uint32 lastScan = 0;
	String discoveryError;

#if JUCE_WINDOWS
	struct RawReport
	{
		RAWINPUT input;
		bool foreground;
	};

	static LRESULT CALLBACK windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
	void runRawInput();
	void readRawInput(HRAWINPUT rawHandle);
	void dispatchRawInput(const RawReport& report);
	void dispatchWindowsMouse(const PhysicalInputDevice&, USHORT flags, USHORT buttons, SHORT wheel, LONG x, LONG y);
	void updateRawRegistration(bool retry = false);
	bool isForeground() const;
	bool captures(const PhysicalInputDevice& device);
	void updateUsbCapture();
	void requestUsbInstall();
	void finishUsbInstall(const String& error);
	bool canCaptureUsb(const PhysicalInputDevice& device) const;

	const DWORD guiThread = GetCurrentThreadId();
	HWND rawWindow = nullptr;
	WaitableEvent rawWindowReady;
	std::thread rawThread;
	bool rawKeyboardRegistered = false, rawMouseRegistered = false;
	bool keyboardRegistrationFailed = false, mouseRegistrationFailed = false;
	bool installingUsb = false;
	String usbInstallError;
	std::atomic<bool> scanPending{ false };
	std::mutex rawMutex;
	std::vector<RawReport> pendingReports;
#else
	void serviceDevice(PhysicalInputDevice& device, bool retry);
	void openDevice(PhysicalInputDevice& device, bool capture);
	void readDevice(PhysicalInputDevice& device);
#endif
};

juce_ImplementSingleton(KeyboardMouseDevices)

KeyboardMouseInput::KeyboardMouseInput(ControllableContainer& parameters, BoolParameter& moduleEnabled,
	Type type, std::function<void(const Event&)> receive, std::function<void()> reset)
	: type(type), moduleEnabled(moduleEnabled),
	inputDevice(new PhysicalInputParameter("Choose the physical " + String(type == Type::keyboard ? "keyboard" : "mouse") + " to use")),
#if JUCE_WINDOWS
	captureInput(new BoolParameter("Capture Input", "Send input from the selected USB device only to Chataigne while this module is enabled. Capture takes over the entire USB device. Requires usbipd-win.", false)),
#else
	captureInput(new BoolParameter("Capture Input", "Send input from the selected device only to Chataigne while this module is enabled.", false)),
#endif
	receive(std::move(receive)), reset(std::move(reset))
{
	parameters.addParameter(inputDevice, 0);
	parameters.addParameter(captureInput);
	captureInput->Controllable::setEnabled(false);
	inputDevice->showWarningInUI = true;
	captureInput->showWarningInUI = true;
	KeyboardMouseDevices::getInstance()->addInput(this);
}

KeyboardMouseInput::~KeyboardMouseInput()
{
	if (auto* devices = KeyboardMouseDevices::getInstanceWithoutCreating()) devices->removeInput(this);
}

bool KeyboardMouseInput::isSpecific() const
{
	return inputDevice->getValueKey() != anyInput && inputDevice->getValueKey().isNotEmpty();
}

bool KeyboardMouseInput::accepts(const String& device) const
{
	return !device.isEmpty() && activeDevice == device && moduleEnabled.boolValue()
		&& inputDevice->getValueData().toString() == device;
}

void KeyboardMouseInput::shutdown()
{
	KeyboardMouseDevices::deleteInstance();
}

bool KeyboardMouseDevices::ready()
{
	return Engine::mainEngine != nullptr && !Engine::mainEngine->isClearing && !Engine::mainEngine->isLoadingFile;
}

void KeyboardMouseDevices::addDevice(std::unique_ptr<PhysicalInputDevice> device, String name)
{
	if (device->id.isEmpty()) return;
	if (name.isEmpty()) name = device->keyboard ? "Keyboard" : "Mouse";
	device->id = String(device->keyboard ? "keyboard:" : "mouse:") + device->id;
	device->label = name + " [" + String::toHexString(device->id.hashCode64()).getLastCharacters(8) + "]";
	device->revision = ++revision;
	devices.push_back(std::move(device));
}

void KeyboardMouseDevices::addInput(KeyboardMouseInput* input)
{
	inputs.add(input);
	if (!isTimerRunning())
	{
		lastScan = Time::getMillisecondCounter() - 1000;
		startTimerHz(100);
	}
}

void KeyboardMouseDevices::removeInput(KeyboardMouseInput* input)
{
	inputs.remove(input);
	if (inputs.isEmpty()) stopTimer();
#if JUCE_WINDOWS
	updateRawRegistration();
	updateUsbCapture();
#else
	for (auto& device : devices)
	{
		if (inputs.isEmpty())
		{
			device->close();
			continue;
		}
		if (!device->captured) continue;
		bool keepCapture = false;
		inputs.call([&](KeyboardMouseInput& other)
		{
			keepCapture |= other.accepts(device->id) && other.captureInput->boolValue();
		});
		if (!keepCapture)
		{
			const bool wasCaptured = device->captured;
			device->close();
			if (wasCaptured) resetDevice(*device);
		}
	}
#endif
}

void KeyboardMouseDevices::updateSelection(KeyboardMouseInput& input)
{
	auto id = input.inputDevice->getValueData().toString();
	const PhysicalInputDevice* selected = nullptr;
	if (input.deviceListRevision != revision || input.selectedDevice != id)
	{
		StringArray available{ anyInput };
		for (auto& device : devices)
		{
			if (input.type == KeyboardMouseInput::Type::keyboard ? !device->keyboard : !device->mouse) continue;
			available.add(device->label);
			if (input.inputDevice->getIndexForKey(device->label) < 0)
				input.inputDevice->addOption(device->label, device->id, false);
			if (device->id == id) input.inputDevice->setValueWithKey(device->label);
		}

		auto current = input.inputDevice->getValueKey();
		for (auto& key : input.inputDevice->getAllKeys())
			if (key != current && !available.contains(key)) input.inputDevice->removeOption(key);
		input.deviceListRevision = revision;
	}

	for (auto& device : devices)
	{
		if (device->id != id) continue;
		if (input.type == KeyboardMouseInput::Type::keyboard ? !device->keyboard : !device->mouse) continue;
		// An ambiguous native identity cannot be used for exclusive capture or routing.
		if (selected != nullptr) { selected = nullptr; break; }
		selected = device.get();
	}

	const bool specific = input.isSpecific();
#if JUCE_WINDOWS
	const bool keyboardInput = input.type == KeyboardMouseInput::Type::keyboard;
	const bool allowCapture = selected != nullptr && canCaptureUsb(*selected);
#else
	const bool allowCapture = selected != nullptr && !(selected->keyboard && selected->mouse);
#endif
	input.captureInput->Controllable::setEnabled(specific && allowCapture);

	String warning = discoveryError;
	if (specific)
	{
		if (selected == nullptr && warning.isEmpty()) warning = "The selected input device is unavailable.";
		if (selected != nullptr) warning = selected->openError;
#if JUCE_WINDOWS
		if (keyboardInput ? keyboardRegistrationFailed : mouseRegistrationFailed)
			warning = "Windows could not register Raw Input for this device type.";
#endif
	}
	input.inputDevice->setWarningMessage(warning, "Device", false);

	String captureWarning;
#if JUCE_WINDOWS
	if (specific && selected != nullptr)
	{
		if (!allowCapture) captureWarning = "Capture requires a dedicated USB keyboard or mouse.";
		else if (selected->captureError.isNotEmpty()) captureWarning = selected->captureError;
		else if (installingUsb && input.captureInput->boolValue()) captureWarning = "Preparing usbipd-win for USB capture.";
		else if (usbInstallError.isNotEmpty()) captureWarning = usbInstallError;
	}
#else
	if (specific && input.captureInput->boolValue())
	{
		if (selected != nullptr)
			captureWarning = allowCapture ? selected->captureError : "This device shares keyboard and mouse input.";
	}
#endif
	input.captureInput->setWarningMessage(captureWarning, "Capture", false);

	const bool active = selected != nullptr && input.moduleEnabled.boolValue();
	const auto activeRevision = active ? selected->revision : -1;
	if (input.selectedDevice != id || input.activeDeviceRevision != activeRevision)
	{
		input.selectedDevice = id;
		input.activeDevice = active ? id : String();
		input.activeDeviceRevision = activeRevision;
		input.reset();
	}
}

void KeyboardMouseDevices::sendEvent(const PhysicalInputDevice& device, const InputEvent& event)
{
	if (!ready()) return;
	inputs.call([&](KeyboardMouseInput& input)
	{
		if ((event.kind == InputEvent::key) == (input.type == KeyboardMouseInput::Type::keyboard)
			&& input.accepts(device.id))
			input.receive(event);
	});
}

void KeyboardMouseDevices::resetDevice(const PhysicalInputDevice& device)
{
	inputs.call([&](KeyboardMouseInput& input)
	{
		if (input.accepts(device.id)) input.reset();
	});
}

void KeyboardMouseDevices::timerCallback()
{
	if (!ready())
	{
#if JUCE_WINDOWS
		updateRawRegistration();
		updateUsbCapture();
#else
		for (auto& device : devices) device->close();
#endif
		return;
	}
	const auto now = Time::getMillisecondCounter();
	bool scan = now - lastScan >= 1000;
#if JUCE_WINDOWS
	scan |= scanPending.exchange(false);
#endif
	if (scan)
	{
		lastScan = now;
		refreshDevices();
	}
	inputs.call([&](KeyboardMouseInput& input) { updateSelection(input); });
#if JUCE_WINDOWS
	updateRawRegistration(scan);
	updateUsbCapture();
	std::vector<RawReport> dispatchReports;
	{
		const std::lock_guard lock(rawMutex);
		pendingReports.swap(dispatchReports);
	}
	for (const auto& report : dispatchReports) dispatchRawInput(report);
#else
	for (auto& device : devices) serviceDevice(*device, scan);
#endif
}

#if JUCE_WINDOWS



KeyboardMouseDevices::KeyboardMouseDevices()
{
	// Receive Raw Input independently of the GUI's message queue.
	rawThread = std::thread([this] { runRawInput(); });
	rawWindowReady.wait();
	if (rawWindow == nullptr) discoveryError = "Windows could not create the Raw Input window.";
}

KeyboardMouseDevices::~KeyboardMouseDevices()
{
	stopTimer();
	for (auto& device : devices) device->close();
	if (rawKeyboardRegistered || rawMouseRegistered)
	{
		const RAWINPUTDEVICE registration[] = { { 1, 6, RIDEV_REMOVE, nullptr }, { 1, 2, RIDEV_REMOVE, nullptr } };
		RegisterRawInputDevices(registration, 2, sizeof(RAWINPUTDEVICE));
	}
	if (rawWindow != nullptr) PostMessageW(rawWindow, WM_CLOSE, 0, 0);
	rawThread.join();
}

void KeyboardMouseDevices::runRawInput()
{
	const auto instance = GetModuleHandleW(nullptr);
	constexpr auto className = L"Chataigne_PhysicalInput";
	WNDCLASSW windowClass{};
	windowClass.lpfnWndProc = windowProc;
	windowClass.hInstance = instance;
	windowClass.lpszClassName = className;
	if (RegisterClassW(&windowClass))
		rawWindow = CreateWindowExW(0, className, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, instance, this);
	rawWindowReady.signal();
	if (rawWindow != nullptr)
	{
		MSG message{};
		while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
	}
	UnregisterClassW(className, instance);
}

LRESULT CALLBACK KeyboardMouseDevices::windowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam)
{
	if (message == WM_NCCREATE)
	{
		auto* create = reinterpret_cast<CREATESTRUCTW*>(lParam);
		SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(create->lpCreateParams));
	}

	if (auto* self = reinterpret_cast<KeyboardMouseDevices*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)))
	{
		if (message == WM_INPUT) self->readRawInput(reinterpret_cast<HRAWINPUT>(lParam));
		else if (message == WM_INPUT_DEVICE_CHANGE)
		{
			const std::lock_guard lock(self->rawMutex);
			self->scanPending = true;
		}
		else if (message == WM_DESTROY) PostQuitMessage(0);
	}
	return DefWindowProcW(hwnd, message, wParam, lParam);
}

void KeyboardMouseDevices::updateRawRegistration(bool retry)
{
	if (rawWindow == nullptr) return;

	bool needKeyboard = false, needMouse = false;
	if (ready())
	{
		inputs.call([&](KeyboardMouseInput& input)
		{
			if (!input.accepts(input.activeDevice)) return;
			if (input.type == KeyboardMouseInput::Type::keyboard)
			{
				needKeyboard = true;
			}
			else needMouse = true;
		});
	}

	auto update = [&](USHORT usage, bool needed, bool& registered, bool& failed)
	{
		if (needed == registered)
		{
			failed = false;
			return;
		}
		if (failed && !retry) return;
		const DWORD flags = needed ? RIDEV_INPUTSINK | RIDEV_DEVNOTIFY : RIDEV_REMOVE;
		const RAWINPUTDEVICE registration{ 1, usage, flags, needed ? rawWindow : nullptr };
		failed = RegisterRawInputDevices(&registration, 1, sizeof(registration)) == FALSE;
		if (!failed) registered = needed;
	};

	update(6, needKeyboard, rawKeyboardRegistered, keyboardRegistrationFailed);
	update(2, needMouse, rawMouseRegistered, mouseRegistrationFailed);
	if (!needKeyboard && !needMouse)
	{
		const std::lock_guard lock(rawMutex);
		pendingReports.clear();
	}
}

bool KeyboardMouseDevices::isForeground() const
{
	return GetWindowThreadProcessId(GetForegroundWindow(), nullptr) == guiThread;
}

bool KeyboardMouseDevices::routesForegroundKeyboard() const
{
	return rawKeyboardRegistered && isForeground();
}

bool KeyboardMouseDevices::captures(const PhysicalInputDevice& device)
{
	bool capture = false;
	inputs.call([&](KeyboardMouseInput& input)
	{
		capture |= input.accepts(device.id) && input.captureInput->boolValue();
	});
	return capture;
}

bool KeyboardMouseDevices::canCaptureUsb(const PhysicalInputDevice& device) const
{
	if (device.usbInstance.isEmpty()) return false;
	const bool presenter = windowsUsbInput::isPresenterReceiver(device.usbInstance);
	if (presenter && !device.keyboard) return false;
	return std::none_of(devices.begin(), devices.end(), [&](const auto& other)
	{
		return other.get() != &device && other->usbInstance.equalsIgnoreCase(device.usbInstance)
			&& (!presenter || other->keyboard);
	});
}

void KeyboardMouseDevices::requestUsbInstall()
{
	if (installingUsb) return;
	installingUsb = true;
	usbInstallError.clear();
	AlertWindow::showAsync(MessageBoxOptions()
		.withIconType(MessageBoxIconType::QuestionIcon)
		.withTitle("Install USB input capture?")
		.withMessage("System-wide capture needs usbipd-win, a free, open-source Windows component. "
			"Chataigne will download it from its official GitHub release. The installation requires administrator approval.")
		.withButton("Install").withButton("Cancel"), [](int result)
	{
		if (result != 1)
		{
			if (auto* self = getInstanceWithoutCreating()) self->finishUsbInstall("USB capture installation was cancelled.");
			return;
		}
		std::thread([]()
		{
			auto error = windowsUsbInput::install();
			MessageManager::callAsync([error = std::move(error)]
			{
				if (auto* self = getInstanceWithoutCreating()) self->finishUsbInstall(error);
			});
		}).detach();
	});
}

void KeyboardMouseDevices::finishUsbInstall(const String& error)
{
	installingUsb = false;
	usbInstallError = error;
	if (error.isNotEmpty())
		inputs.call([](KeyboardMouseInput& input) { if (input.isSpecific()) input.captureInput->setValue(false); });
}

void KeyboardMouseDevices::updateUsbCapture()
{
	const bool appReady = ready();
	for (auto& device : devices)
	{
		const bool requested = appReady && canCaptureUsb(*device) && captures(*device);
		if (device->usbCapture != nullptr)
		{
			if (!requested) device->usbCapture->stop();
			const bool stopped = device->usbCapture->isStopped();
			const bool active = !stopped && device->usbCapture->isActive();
			if (device->captured != active)
			{
				device->captured = active;
				resetDevice(*device);
			}
			if (requested && active)
				for (const auto& event : device->usbCapture->takeEvents()) sendEvent(*device, event);
			if (stopped)
			{
				device->captureError = device->usbCapture->getError();
				device->usbCapture.reset();
				scanPending = true;
			}
		}
		if (!requested)
		{
			device->captureRequested = false;
			device->captureError.clear();
		}
		else if (device->usbCapture == nullptr && !device->captureRequested && device->handle != nullptr)
		{
			if (!windowsUsbInput::executable().existsAsFile())
			{
				requestUsbInstall();
				continue;
			}
			device->captureRequested = true;
			device->captureError.clear();
			usbInstallError.clear();
			device->usbCapture = std::make_unique<windowsUsbInput::Capture>(device->usbInstance, device->keyboard);
		}
	}
}

void KeyboardMouseDevices::refreshDevices()
{
	UINT count = 0;
	if (GetRawInputDeviceList(nullptr, &count, sizeof(RAWINPUTDEVICELIST)) != 0) return;
	std::vector<RAWINPUTDEVICELIST> connected(count);
	if (count != 0)
	{
		count = GetRawInputDeviceList(connected.data(), &count, sizeof(RAWINPUTDEVICELIST));
		if (count == UINT(-1)) return;
		connected.resize(count);
	}

	for (auto it = devices.begin(); it != devices.end();)
	{
		if (std::any_of(connected.begin(), connected.end(), [&](const auto& entry) { return entry.hDevice == (*it)->handle; }))
			++it;
		else if ((*it)->usbCapture != nullptr)
		{
			(*it)->handle = nullptr;
			++it;
		}
		else
		{
			it = devices.erase(it);
			++revision;
		}
	}

	for (auto& entry : connected)
	{
		if (entry.dwType != RIM_TYPEKEYBOARD && entry.dwType != RIM_TYPEMOUSE) continue;
		if (std::any_of(devices.begin(), devices.end(), [&](const auto& device) { return device->handle == entry.hDevice; }))
			continue;

		UINT size = 0;
		if (GetRawInputDeviceInfoW(entry.hDevice, RIDI_DEVICENAME, nullptr, &size) == UINT(-1) || size == 0) continue;
		std::vector<WCHAR> pathBuffer(size + 1, 0);
		if (GetRawInputDeviceInfoW(entry.hDevice, RIDI_DEVICENAME, pathBuffer.data(), &size) == UINT(-1)) continue;
		String path(pathBuffer.data());
		const auto id = String(entry.dwType == RIM_TYPEKEYBOARD ? "keyboard:" : "mouse:") + path.toLowerCase();
		auto existing = std::find_if(devices.begin(), devices.end(), [&](const auto& device) { return device->id == id; });
		if (existing != devices.end())
		{
			(*existing)->handle = entry.hDevice;
			continue;
		}

		auto device = std::make_unique<PhysicalInputDevice>();
		device->handle = entry.hDevice;
		device->keyboard = entry.dwType == RIM_TYPEKEYBOARD;
		device->mouse = entry.dwType == RIM_TYPEMOUSE;
		device->id = path.toLowerCase();
		device->usbInstance = windowsUsbInput::parentUsbInstance(path);
		auto name = getRawInputName(path);
		addDevice(std::move(device), name);
	}
}

void KeyboardMouseDevices::readRawInput(HRAWINPUT rawHandle)
{
	RawReport report{};
	UINT size = sizeof(report.input);
	if (GetRawInputData(rawHandle, RID_INPUT, &report.input, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return;

	const auto& raw = report.input;
	report.foreground = raw.header.dwType == RIM_TYPEKEYBOARD && isForeground();
	const std::lock_guard lock(rawMutex);
	// Bound the backlog if the UI is paused or blocked.
	if (pendingReports.size() < 4096) pendingReports.push_back(report);
}

void KeyboardMouseDevices::dispatchRawInput(const RawReport& report)
{
	if (!ready()) return;
	const auto& raw = report.input;
	auto it = std::find_if(devices.begin(), devices.end(), [&](const auto& device) { return device->handle == raw.header.hDevice; });

	if (it != devices.end() && (*it)->captured) return;
	if (raw.header.dwType == RIM_TYPEKEYBOARD && rawKeyboardRegistered)
	{
		const auto& key = raw.data.keyboard;
		int code = key.VKey;
		if (code == 0xff || key.MakeCode == 0xff) return;

		const bool extended = (key.Flags & RI_KEY_E0) != 0;
		if (code == VK_SHIFT)
			code = MapVirtualKeyW(key.MakeCode, MAPVK_VSC_TO_VK_EX);
		else if (code == VK_CONTROL)
			code = extended ? VK_RCONTROL : VK_LCONTROL;
		else if (code == VK_MENU)
			code = extended ? VK_RMENU : VK_LMENU;
		if (code == 0) return;

		const InputEvent event{ InputEvent::key, code, (key.Flags & RI_KEY_BREAK) == 0 };
		if (it != devices.end()) sendEvent(**it, event);
		if (report.foreground && raw.header.hDevice != nullptr)
			if (auto* hook = KeyboardHooker::getInstanceWithoutCreating())
				hook->listeners.call(&KeyboardHooker::Listener::keyChanged, code, event.pressed);
		return;
	}

	if (raw.header.dwType != RIM_TYPEMOUSE || !rawMouseRegistered || it == devices.end()) return;
	const auto& mouse = raw.data.mouse;
	dispatchWindowsMouse(**it, mouse.usFlags, mouse.usButtonFlags, static_cast<SHORT>(mouse.usButtonData), mouse.lLastX, mouse.lLastY);
}

void KeyboardMouseDevices::dispatchWindowsMouse(const PhysicalInputDevice& device, USHORT flags, USHORT buttons, SHORT wheel, LONG x, LONG y)
{
	const bool absolute = (flags & MOUSE_MOVE_ABSOLUTE) != 0;
	if (absolute || x != 0 || y != 0)
	{
		InputEvent event{ InputEvent::move };
		event.absolute = absolute;
		event.entireDesktop = (flags & MOUSE_VIRTUAL_DESKTOP) != 0;
		event.position = Point<float>(static_cast<float>(x), static_cast<float>(y));
		if (absolute) event.position /= 65535.0f;
		sendEvent(device, event);
	}

	constexpr USHORT buttonFlags[][2] = {
		{ RI_MOUSE_LEFT_BUTTON_DOWN, RI_MOUSE_LEFT_BUTTON_UP },
		{ RI_MOUSE_RIGHT_BUTTON_DOWN, RI_MOUSE_RIGHT_BUTTON_UP },
		{ RI_MOUSE_MIDDLE_BUTTON_DOWN, RI_MOUSE_MIDDLE_BUTTON_UP },
		{ RI_MOUSE_BUTTON_4_DOWN, RI_MOUSE_BUTTON_4_UP },
		{ RI_MOUSE_BUTTON_5_DOWN, RI_MOUSE_BUTTON_5_UP }
	};
	for (int i = 0; i < 5; ++i)
	{
		if (buttons & buttonFlags[i][0]) sendEvent(device, { InputEvent::button, i, true });
		if (buttons & buttonFlags[i][1]) sendEvent(device, { InputEvent::button, i, false });
	}

	const float delta = wheel / static_cast<float>(WHEEL_DELTA);
	if (buttons & RI_MOUSE_WHEEL) sendEvent(device, { InputEvent::wheel, 0, false, delta, false });
	if (buttons & RI_MOUSE_HWHEEL) sendEvent(device, { InputEvent::wheel, 0, false, -delta, true });
}

juce_ImplementSingleton(KeyboardHooker)

KeyboardHooker::KeyboardHooker() :
	keyboardhook(nullptr)
{
	keyboardhook = SetWindowsHookEx(WH_KEYBOARD_LL, &KeyboardHooker::keyboardCallback, NULL, 0);
	if (keyboardhook == nullptr)
	{
		LOGERROR("Error hooking keyboard :\n" << String(GetLastError()));
	}

	for (int i = 0; i < 192; i++)
	{
		keyMap.set(keyCodes[i], keyNames[i]);
	}
}

KeyboardHooker::~KeyboardHooker()
{
	UnhookWindowsHookEx(keyboardhook);
}

LRESULT __stdcall KeyboardHooker::keyboardCallback(int nCode, WPARAM wParam, LPARAM lParam)
{
	auto* hook = KeyboardHooker::getInstanceWithoutCreating();
	if (nCode == HC_ACTION && hook != nullptr && Engine::mainEngine != nullptr && !Engine::mainEngine->isClearing)
	{
		const auto& key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(lParam);
		auto* devices = KeyboardMouseDevices::getInstanceWithoutCreating();
		if ((key.flags & LLKHF_INJECTED) != 0 || devices == nullptr || !devices->routesForegroundKeyboard())
			hook->listeners.call(&Listener::keyChanged, key.vkCode, (key.flags & LLKHF_UP) == 0);
	}

	return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

String KeyboardHooker::getKeyName(int keyCode)
{
	if (keyMap.contains(keyCode)) return keyMap[keyCode];
	return "";
}


juce_ImplementSingleton(MouseHooker)

MouseHooker::MouseHooker() :
	mousehook(nullptr)
{
	mousehook = SetWindowsHookEx(WH_MOUSE_LL, &MouseHooker::mouseCallback, NULL, 0);
	if (mousehook == nullptr)
	{
		LOGERROR("Error hooking mouse :\n" << String(GetLastError()));
	}
}

MouseHooker::~MouseHooker()
{
	UnhookWindowsHookEx(mousehook);
}

LRESULT __stdcall MouseHooker::mouseCallback(int nCode, WPARAM wParam, LPARAM lParam)
{
	if (Engine::mainEngine != nullptr && !Engine::mainEngine->isClearing && MouseHooker::getInstanceWithoutCreating() != nullptr)
	{
		MSLLHOOKSTRUCT* pMouseStruct = (MSLLHOOKSTRUCT*)lParam;

		if (nCode == 0)
		{
			switch (wParam)
			{


			case WM_MOUSEMOVE:
				MouseHooker::getInstance()->listeners.call(&Listener::mouseChanged, pMouseStruct->pt.x, pMouseStruct->pt.y, 0);
				break;
			case WM_MOUSEWHEEL:
				MouseHooker::getInstance()->listeners.call(&Listener::mouseWheelChanged, GET_WHEEL_DELTA_WPARAM(pMouseStruct->mouseData), false);
				break;
			case WM_MOUSEHWHEEL:
				MouseHooker::getInstance()->listeners.call(&Listener::mouseWheelChanged, GET_WHEEL_DELTA_WPARAM(pMouseStruct->mouseData), true);
				break;

			case WM_LBUTTONDOWN:
				MouseHooker::getInstance()->listeners.call(&Listener::mouseButtonChanged, 0, true);
				break;
			case WM_LBUTTONUP:
				MouseHooker::getInstance()->listeners.call(&Listener::mouseButtonChanged, 0, false);
				break;

			case WM_RBUTTONDOWN:
				MouseHooker::getInstance()->listeners.call(&Listener::mouseButtonChanged, 1, true);
				break;

			case WM_RBUTTONUP:
				MouseHooker::getInstance()->listeners.call(&Listener::mouseButtonChanged, 1, false);
				break;

			case WM_MBUTTONDOWN:
				MouseHooker::getInstance()->listeners.call(&Listener::mouseButtonChanged, 2, true);
				break;

			case WM_MBUTTONUP:
				MouseHooker::getInstance()->listeners.call(&Listener::mouseButtonChanged, 2, false);
				break;

			case WM_XBUTTONDOWN:
				MouseHooker::getInstance()->listeners.call(&Listener::mouseButtonChanged, GET_XBUTTON_WPARAM(pMouseStruct->mouseData) + 2, true);
				break;

			case WM_XBUTTONUP:
				MouseHooker::getInstance()->listeners.call(&Listener::mouseButtonChanged, GET_XBUTTON_WPARAM(pMouseStruct->mouseData) + 2, false);
				break;
			}
		}
	}

	return CallNextHookEx(MouseHooker::getInstance()->mousehook, nCode, wParam, lParam);
}

#else
KeyboardMouseDevices::KeyboardMouseDevices() = default;

KeyboardMouseDevices::~KeyboardMouseDevices()
{
	stopTimer();
}

void KeyboardMouseDevices::serviceDevice(PhysicalInputDevice& device, bool retry)
{
	bool listen = false;
	bool capture = false;
	inputs.call([&](KeyboardMouseInput& input)
	{
		if (!input.accepts(device.id)) return;
		listen = true;
		capture |= input.captureInput->boolValue();
	});
	capture = capture && !(device.keyboard && device.mouse);
	if (!listen || !ready())
	{
		device.close();
		return;
	}

	const bool changeMode = capture != device.captureRequested;
	if (changeMode || device.openError.isEmpty() || retry) openDevice(device, capture);
	readDevice(device);
}

#if JUCE_MAC
void KeyboardMouseDevices::refreshDevices()
{
	io_iterator_t iterator = IO_OBJECT_NULL;
	if (IOServiceGetMatchingServices(kIOMasterPortDefault, IOServiceMatching("IOHIDDevice"), &iterator) != KERN_SUCCESS)
	{
		discoveryError = "Could not enumerate macOS HID devices.";
		return;
	}
	discoveryError.clear();

	Array<uint64_t> connected;
	while (auto service = IOIteratorNext(iterator))
	{
		uint64_t serviceId = 0;
		if (IORegistryEntryGetRegistryEntryID(service, &serviceId) != KERN_SUCCESS)
		{
			IOObjectRelease(service);
			continue;
		}
		connected.add(serviceId);
		if (std::none_of(devices.begin(), devices.end(), [&](const auto& device) { return device->serviceId == serviceId; }))
		{
			auto device = std::make_unique<PhysicalInputDevice>();
			device->handle = IOHIDDeviceCreate(kCFAllocatorDefault, service);
			device->serviceId = serviceId;
			if (device->handle != nullptr)
			{
				device->keyboard = IOHIDDeviceConformsTo(device->handle, kHIDPage_GenericDesktop, kHIDUsage_GD_Keyboard)
					|| IOHIDDeviceConformsTo(device->handle, kHIDPage_GenericDesktop, kHIDUsage_GD_Keypad);
				device->mouse = IOHIDDeviceConformsTo(device->handle, kHIDPage_GenericDesktop, kHIDUsage_GD_Mouse);

				io_string_t path{};
				if ((device->keyboard || device->mouse) && IORegistryEntryGetPath(service, kIOServicePlane, path) == KERN_SUCCESS)
				{
					const auto get = [&](CFStringRef key) { return getHIDProperty(device->handle, key); };
					const auto name = get(CFSTR(kIOHIDProductKey));
					device->id = "mac:" + String::fromUTF8(path) + ":" + get(CFSTR(kIOHIDVendorIDKey)) + ":"
						+ get(CFSTR(kIOHIDProductIDKey)) + ":" + get(CFSTR(kIOHIDSerialNumberKey));
					addDevice(std::move(device), name);
				}
			}
		}
		IOObjectRelease(service);
	}
	IOObjectRelease(iterator);

	for (auto it = devices.begin(); it != devices.end();)
	{
		if (connected.contains((*it)->serviceId)) ++it;
		else
		{
			it = devices.erase(it);
			++revision;
		}
	}
}

void KeyboardMouseDevices::openDevice(PhysicalInputDevice& device, bool capture)
{
	if (device.queue != nullptr && device.captureRequested == capture) return;

	const bool modeChanged = device.queue != nullptr;
	device.close();
	device.captureRequested = capture;
	IOReturn result = IOHIDDeviceOpen(device.handle, capture ? kIOHIDOptionsTypeSeizeDevice : kIOHIDOptionsTypeNone);
	if (result != kIOReturnSuccess && capture)
	{
		device.captureError = "macOS could not capture the selected device (" + String::toHexString(result) + ").";
		result = IOHIDDeviceOpen(device.handle, kIOHIDOptionsTypeNone);
	}
	else
	{
		device.captured = capture && result == kIOReturnSuccess;
	}

	if (result == kIOReturnSuccess)
	{
		auto elements = IOHIDDeviceCopyMatchingElements(device.handle, nullptr, kIOHIDOptionsTypeNone);
		if (elements != nullptr)
		{
			device.queue = IOHIDQueueCreate(kCFAllocatorDefault, device.handle, 512, kIOHIDOptionsTypeNone);
			if (device.queue != nullptr)
			{
				for (CFIndex i = 0; i < CFArrayGetCount(elements); ++i)
				{
					auto element = static_cast<IOHIDElementRef>(const_cast<void*>(CFArrayGetValueAtIndex(elements, i)));
					const auto type = IOHIDElementGetType(element);
					const auto page = IOHIDElementGetUsagePage(element);
					if (type >= kIOHIDElementTypeInput_Misc && type <= kIOHIDElementTypeInput_ScanCodes
						&& (page == kHIDPage_KeyboardOrKeypad || page == kHIDPage_Button
							|| page == kHIDPage_GenericDesktop || page == kHIDPage_Consumer))
						IOHIDQueueAddElement(device.queue, element);
				}
				IOHIDQueueStart(device.queue);
			}
			CFRelease(elements);
		}
		if (device.queue == nullptr)
		{
			IOHIDDeviceClose(device.handle, kIOHIDOptionsTypeNone);
			device.captured = false;
			result = kIOReturnError;
		}
	}

	if (result != kIOReturnSuccess)
		device.openError = "Could not read the selected HID device. Check Chataigne’s macOS Input Monitoring permission.";
	if (modeChanged) resetDevice(device);
}

void KeyboardMouseDevices::readDevice(PhysicalInputDevice& device)
{
	if (device.queue == nullptr) return;
	for (int i = 0; i < 2048; ++i)
	{
		auto value = IOHIDQueueCopyNextValue(device.queue);
		if (value == nullptr) break;

		auto element = IOHIDValueGetElement(value);
		const auto page = IOHIDElementGetUsagePage(element);
		const auto usage = IOHIDElementGetUsage(element);
		const auto number = IOHIDValueGetIntegerValue(value);
		if (device.keyboard && page == kHIDPage_KeyboardOrKeypad)
		{
			if (auto key = hidKeyCode(usage)) sendEvent(device, { InputEvent::key, key, number != 0 });
		}
		else if (device.mouse)
		{
			if (page == kHIDPage_Button && usage >= 1 && usage <= 5)
				sendEvent(device, { InputEvent::button, static_cast<int>(usage) - 1, number != 0 });
			else if (page == kHIDPage_GenericDesktop && usage == kHIDUsage_GD_Wheel && number != 0)
				sendEvent(device, { InputEvent::wheel, 0, false, static_cast<float>(number), false });
			else if (page == kHIDPage_Consumer && usage == 0x0238 && number != 0) // AC Pan
				sendEvent(device, { InputEvent::wheel, 0, false, -static_cast<float>(number), true });
			else if (page == kHIDPage_GenericDesktop && (usage == kHIDUsage_GD_X || usage == kHIDUsage_GD_Y))
			{
				InputEvent event{ InputEvent::move };
				const bool x = usage == kHIDUsage_GD_X;
				if (IOHIDElementIsRelative(element))
				{
					event.position = x ? Point<float>(number, 0) : Point<float>(0, number);
					if (number != 0) sendEvent(device, event);
				}
				else
				{
					const auto minimum = IOHIDElementGetLogicalMin(element);
					const auto range = IOHIDElementGetLogicalMax(element) - minimum;
					if (range > 0)
					{
						const float coordinate = static_cast<float>(number - minimum) / static_cast<float>(range);
						if (x) { device.absolutePosition.x = coordinate; device.hasAbsoluteX = true; }
						else { device.absolutePosition.y = coordinate; device.hasAbsoluteY = true; }
						if (device.hasAbsoluteX && device.hasAbsoluteY)
						{
							event.absolute = true;
							event.position = device.absolutePosition;
							sendEvent(device, event);
						}
					}
				}
			}
		}
		CFRelease(value);
		if (device.queue == nullptr) break;
	}
}
#elif JUCE_LINUX
void KeyboardMouseDevices::refreshDevices()
{
	const auto nodes = File("/dev/input").findChildFiles(File::findFiles, false, "event*");
	auto matches = [](const PhysicalInputDevice& device, const File& node)
	{
		struct stat info{};
		return node.getFullPathName() == device.path && stat(device.path.toRawUTF8(), &info) == 0 && info.st_ino == device.inode;
	};
	for (auto it = devices.begin(); it != devices.end();)
	{
		if (std::any_of(nodes.begin(), nodes.end(), [&](const File& node) { return matches(**it, node); })) ++it;
		else
		{
			it = devices.erase(it);
			++revision;
		}
	}

	bool permissionDenied = false;
	for (auto& node : nodes)
	{
		if (std::any_of(devices.begin(), devices.end(), [&](const auto& device) { return matches(*device, node); })) continue;
		auto device = std::make_unique<PhysicalInputDevice>();
		device->path = node.getFullPathName();
		device->fd = ::open(device->path.toRawUTF8(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (device->fd < 0)
		{
			permissionDenied |= errno == EACCES;
			continue;
		}
		struct stat info{};
		if (fstat(device->fd, &info) != 0) continue;
		device->inode = info.st_ino;

		unsigned long keyBits[KEY_MAX / (sizeof(unsigned long) * 8) + 1]{};
		unsigned long relBits[REL_MAX / (sizeof(unsigned long) * 8) + 1]{};
		unsigned long absBits[ABS_MAX / (sizeof(unsigned long) * 8) + 1]{};
		ioctl(device->fd, EVIOCGBIT(EV_KEY, sizeof(keyBits)), keyBits);
		ioctl(device->fd, EVIOCGBIT(EV_REL, sizeof(relBits)), relBits);
		ioctl(device->fd, EVIOCGBIT(EV_ABS, sizeof(absBits)), absBits);
		device->keyboard = hasInputBit(keyBits, KEY_ENTER) && (hasInputBit(keyBits, KEY_SPACE)
			|| hasInputBit(keyBits, KEY_KP1) || hasInputBit(keyBits, KEY_F1));
		device->mouse = hasInputBit(keyBits, BTN_LEFT)
			&& ((hasInputBit(relBits, REL_X) && hasInputBit(relBits, REL_Y))
				|| (hasInputBit(absBits, ABS_X) && hasInputBit(absBits, ABS_Y)));
		if (!device->keyboard && !device->mouse) continue;

		char name[256]{}, physical[256]{}, serial[256]{};
		input_id id{};
		ioctl(device->fd, EVIOCGID, &id);
		ioctl(device->fd, EVIOCGNAME(sizeof(name) - 1), name);
		ioctl(device->fd, EVIOCGPHYS(sizeof(physical) - 1), physical);
		ioctl(device->fd, EVIOCGUNIQ(sizeof(serial) - 1), serial);
		auto location = String::fromUTF8(physical);
		if (location.isEmpty()) location = File("/sys/class/input").getChildFile(node.getFileName()).getLinkedTarget().getFullPathName();
		device->id = "linux:" + String(id.bustype) + ":" + String(id.vendor) + ":" + String(id.product) + ":"
			+ String::fromUTF8(serial) + ":" + location + ":" + String::fromUTF8(name);
		device->highResWheel = hasInputBit(relBits, REL_WHEEL_HI_RES);
		device->highResHWheel = hasInputBit(relBits, REL_HWHEEL_HI_RES);
		device->close();
		addDevice(std::move(device), String::fromUTF8(name));
	}

	discoveryError = permissionDenied ? "Some physical input devices are unavailable. Check read access to /dev/input/event*." : String();
}

void KeyboardMouseDevices::openDevice(PhysicalInputDevice& device, bool capture)
{
	if (device.fd < 0)
	{
		device.fd = ::open(device.path.toRawUTF8(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		struct stat info{};
		if (device.fd < 0 || fstat(device.fd, &info) != 0 || info.st_ino != device.inode)
		{
			device.close();
			device.captureRequested = capture;
			device.openError = "Could not read the selected input device at " + device.path + ".";
			return;
		}
		device.openError.clear();
		device.absX = {};
		device.absY = {};
		ioctl(device.fd, EVIOCGABS(ABS_X), &device.absX);
		ioctl(device.fd, EVIOCGABS(ABS_Y), &device.absY);
	}

	if (device.captureRequested != capture)
	{
		device.captureRequested = capture;
		device.captureError.clear();
		if (capture || device.captured)
		{
			if (ioctl(device.fd, EVIOCGRAB, capture ? 1 : 0) == 0) device.captured = capture;
			else if (capture) device.captureError = "Linux could not capture the selected device (" + String(strerror(errno)) + ").";
			else device.close(); // Closing the descriptor also releases the grab.
		}
	}
}

void KeyboardMouseDevices::readDevice(PhysicalInputDevice& device)
{
	if (device.fd < 0) return;
	input_event events[64];
	for (int batch = 0; batch < 32; ++batch)
	{
		const auto bytes = ::read(device.fd, events, sizeof(events));
		if (bytes <= 0)
		{
			if (bytes == 0 || (errno != EAGAIN && errno != EINTR))
			{
				device.close();
				resetDevice(device);
			}
			break;
		}
		for (size_t i = 0; i < static_cast<size_t>(bytes) / sizeof(input_event); ++i)
		{
			const auto& event = events[i];
			if (event.type == EV_SYN && event.code == SYN_DROPPED)
			{
				device.droppingEvents = true;
				device.relativeMotion = {};
				device.absoluteMoved = false;
				resetDevice(device);
				continue;
			}
			if (event.type == EV_SYN && event.code == SYN_REPORT)
			{
				device.droppingEvents = false;
				if (!device.relativeMotion.isOrigin())
				{
					InputEvent movement{ InputEvent::move };
					movement.position = device.relativeMotion;
					device.relativeMotion = {};
					sendEvent(device, movement);
				}
				if (device.absoluteMoved)
				{
					InputEvent movement{ InputEvent::move };
					movement.absolute = true;
					auto normalize = [](const input_absinfo& axis)
					{
						return static_cast<float>(axis.value - axis.minimum) / static_cast<float>(axis.maximum - axis.minimum);
					};
					movement.position = { normalize(device.absX), normalize(device.absY) };
					device.absoluteMoved = false;
					sendEvent(device, movement);
				}
			}
			else if (device.droppingEvents) continue;
			else if (event.type == EV_KEY)
			{
				constexpr int buttons[] = { BTN_LEFT, BTN_RIGHT, BTN_MIDDLE, BTN_SIDE, BTN_EXTRA };
				auto button = std::find(std::begin(buttons), std::end(buttons), event.code);
				if (device.mouse && button != std::end(buttons))
					sendEvent(device, { InputEvent::button, static_cast<int>(button - std::begin(buttons)), event.value != 0 });
				else if (device.keyboard && event.code > 0 && (event.code < BTN_MISC || event.code >= KEY_OK))
					sendEvent(device, { InputEvent::key, evdevKeyCode(event.code), event.value != 0 });
			}
			else if (device.mouse && event.type == EV_REL)
			{
				switch (event.code)
				{
				case REL_X: device.relativeMotion.x += event.value; break;
				case REL_Y: device.relativeMotion.y += event.value; break;
				case REL_WHEEL:
					if (!device.highResWheel) sendEvent(device, { InputEvent::wheel, 0, false, static_cast<float>(event.value), false });
					break;
				case REL_HWHEEL:
					if (!device.highResHWheel) sendEvent(device, { InputEvent::wheel, 0, false, -static_cast<float>(event.value), true });
					break;
				case REL_WHEEL_HI_RES: sendEvent(device, { InputEvent::wheel, 0, false, event.value / 120.0f, false }); break;
				case REL_HWHEEL_HI_RES: sendEvent(device, { InputEvent::wheel, 0, false, -event.value / 120.0f, true }); break;
				}
			}
			else if (device.mouse && event.type == EV_ABS && device.absX.maximum > device.absX.minimum
				&& device.absY.maximum > device.absY.minimum)
			{
				if (event.code == ABS_X) { device.absX.value = event.value; device.absoluteMoved = true; }
				else if (event.code == ABS_Y) { device.absY.value = event.value; device.absoluteMoved = true; }
			}

			if (device.fd < 0) return; // A callback removed the last capture owner.
		}
	}
}
#endif
#endif
