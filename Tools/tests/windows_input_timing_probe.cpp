#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <chrono>
#include <cwchar>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace
{
	enum Control { F8, F9, Space, RightButton };
	struct Event
	{
		Control control;
		bool down, hook, injected, blocked;
		DWORD messageTime;
		std::chrono::steady_clock::time_point arrival, hookReturn;
		unsigned device = 0;
		bool deviceKnownAtHook = false;
		bool consumed = false;
		bool window = false;
		bool queued = false;
		int phase = 0;
	};

	HWND testWindow = nullptr;
	HANDLE rawArrived = nullptr;
	std::mutex eventsLock;
	std::vector<Event> events;
	std::vector<HANDLE> devices;
	const auto start = std::chrono::steady_clock::now();
	std::atomic<unsigned> selectedMouse{ 0 };
	std::atomic<unsigned> selectedKeyboard{ 0 };
	std::atomic<int> driverFreePhase{ 0 };
	std::atomic<HWND> rawWindow{ nullptr };
	HWND rawReceiver = nullptr;
	std::atomic<DWORD> rawObserverPid{ 0 };
	constexpr ULONG_PTR rawPacketId = 0x43485241;
	bool keyboardOnly = false, blockedKeyTest = false;
	unsigned focusedKeyboardCallbacks = 0, keyboardCallbacks = 0;
	DWORD keyboardHookError = 0, mouseHookError = 0, rawInputError = 0, queueHookError = 0;

	bool testIsFocused()
	{
		return testWindow != nullptr && GetForegroundWindow() == testWindow;
	}

	unsigned findMatchingDevice(const Event& hook)
	{
		const std::lock_guard lock(eventsLock);
		Event* match = nullptr;
		for (auto event = events.rbegin(); event != events.rend(); ++event)
		{
			if (event->arrival + std::chrono::milliseconds(30) < hook.arrival) break;
			if (event->hook || event->window || event->consumed || event->control != hook.control || event->down != hook.down
				|| event->messageTime != hook.messageTime) continue;
			if (match != nullptr) return 0;
			match = &*event;
		}
		if (match == nullptr || match->device == 0) return 0;
		match->consumed = true;
		return match->device;
	}

	void matchAndRecord(Event& hook)
	{
		hook.phase = driverFreePhase.load();
		if (hook.phase != 1)
		{
			// The Raw Input window can continue pumping while this callback waits.
			const auto deadline = hook.arrival + std::chrono::milliseconds(8);
			hook.device = findMatchingDevice(hook);
			while (hook.device == 0 && std::chrono::steady_clock::now() < deadline)
			{
				WaitForSingleObject(rawArrived, 1);
				hook.device = findMatchingDevice(hook);
			}
		}
		hook.deviceKnownAtHook = hook.device != 0;
		if ((hook.control == RightButton || ((keyboardOnly || hook.queued) && hook.control == F8))
			&& hook.deviceKnownAtHook && !hook.injected)
		{
			auto& selected = hook.control == RightButton ? selectedMouse : selectedKeyboard;
			const auto target = selected.load();
			if (target == 0 && !hook.down)
			{
				selected = hook.device;
				PostMessageW(testWindow, WM_APP, 0, 0);
			}
			else
			{
				hook.blocked = target != 0 && hook.device == target;
			}
		}
		hook.hookReturn = std::chrono::steady_clock::now();
		{
			const std::lock_guard lock(eventsLock);
			events.push_back(hook);
		}
	}

	LRESULT finishHook(Event hook, int code, WPARAM message, LPARAM data)
	{
		matchAndRecord(hook);
		return hook.blocked ? 1 : CallNextHookEx(nullptr, code, message, data);
	}

	LRESULT CALLBACK keyboardHook(int code, WPARAM message, LPARAM data)
	{
		if (code == HC_ACTION && driverFreePhase.load() != 2) ++keyboardCallbacks;
		if (code == HC_ACTION && driverFreePhase.load() != 2 && testIsFocused())
		{
			++focusedKeyboardCallbacks;
			const auto& key = *reinterpret_cast<const KBDLLHOOKSTRUCT*>(data);
			if (key.vkCode == VK_F8 || key.vkCode == VK_F9 || key.vkCode == VK_SPACE)
			{
				const auto control = key.vkCode == VK_F8 ? F8 : key.vkCode == VK_F9 ? F9 : Space;
				return finishHook({ control, (key.flags & LLKHF_UP) == 0, true,
					(key.flags & LLKHF_INJECTED) != 0, key.vkCode == VK_F9, key.time, std::chrono::steady_clock::now(), {} },
					code, message, data);
			}
		}
		return CallNextHookEx(nullptr, code, message, data);
	}

	LRESULT CALLBACK queueHook(int code, WPARAM removal, LPARAM data)
	{
		if (code == HC_ACTION && removal == PM_REMOVE && driverFreePhase.load() == 2)
		{
			auto& message = *reinterpret_cast<MSG*>(data);
			if (message.hwnd == testWindow && (message.message == WM_KEYDOWN || message.message == WM_KEYUP)
				&& (message.wParam == VK_F8 || message.wParam == VK_SPACE))
			{
				Event event{ message.wParam == VK_F8 ? F8 : Space, message.message == WM_KEYDOWN, true,
					false, false, message.time, std::chrono::steady_clock::now(), {} };
				event.queued = true;
				matchAndRecord(event);
				if (event.blocked)
				{
					message.message = WM_NULL;
					message.wParam = 0;
					message.lParam = 0;
				}
			}
		}
		return CallNextHookEx(nullptr, code, removal, data);
	}

	LRESULT CALLBACK mouseHook(int code, WPARAM message, LPARAM data)
	{
		if (code == HC_ACTION && (message == WM_RBUTTONDOWN || message == WM_RBUTTONUP) && testIsFocused())
		{
			const auto& mouse = *reinterpret_cast<const MSLLHOOKSTRUCT*>(data);
			return finishHook({ RightButton, message == WM_RBUTTONDOWN, true, (mouse.flags & LLMHF_INJECTED) != 0,
				false, mouse.time, std::chrono::steady_clock::now(), {} }, code, message, data);
		}
		return CallNextHookEx(nullptr, code, message, data);
	}

	void recordRawInput(HRAWINPUT input)
	{
		RAWINPUT raw{};
		UINT size = sizeof(raw);
		if (GetRawInputData(input, RID_INPUT, &raw, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return;
		Event event{};
		event.arrival = std::chrono::steady_clock::now();
		event.messageTime = static_cast<DWORD>(GetMessageTime());
		event.phase = driverFreePhase.load();
		if (raw.header.dwType == RIM_TYPEKEYBOARD
			&& (raw.data.keyboard.VKey == VK_F8 || raw.data.keyboard.VKey == VK_F9 || raw.data.keyboard.VKey == VK_SPACE))
		{
			event.control = raw.data.keyboard.VKey == VK_F8 ? F8 : raw.data.keyboard.VKey == VK_F9 ? F9 : Space;
			event.down = (raw.data.keyboard.Flags & RI_KEY_BREAK) == 0;
		}
		else if (raw.header.dwType == RIM_TYPEMOUSE
			&& (raw.data.mouse.usButtonFlags & (RI_MOUSE_RIGHT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_UP)) != 0)
		{
			event.control = RightButton;
			event.down = (raw.data.mouse.usButtonFlags & RI_MOUSE_RIGHT_BUTTON_DOWN) != 0;
		}
		else return;
		{
			const std::lock_guard lock(eventsLock);
			if (raw.header.hDevice != nullptr)
			{
				unsigned ordinal = 0;
				while (ordinal < devices.size() && devices[ordinal] != raw.header.hDevice) ++ordinal;
				if (ordinal == devices.size()) devices.push_back(raw.header.hDevice);
				event.device = ordinal + 1;
			}
			if (rawReceiver == nullptr) events.push_back(event);
		}
		if (rawReceiver == nullptr) SetEvent(rawArrived);
		else
		{
			COPYDATASTRUCT packet{ rawPacketId, sizeof(event), &event };
			DWORD_PTR reply = 0;
			SendMessageTimeoutW(rawReceiver, WM_COPYDATA, reinterpret_cast<WPARAM>(rawWindow.load()),
				reinterpret_cast<LPARAM>(&packet), SMTO_BLOCK | SMTO_ABORTIFHUNG, 20, &reply);
		}
	}

	LRESULT CALLBACK windowProc(HWND window, UINT message, WPARAM wParam, LPARAM lParam)
	{
		if (message == WM_INPUT && testIsFocused()) recordRawInput(reinterpret_cast<HRAWINPUT>(lParam));
		if (message == WM_APP) InvalidateRect(window, nullptr, TRUE);
		if (message == WM_COPYDATA && window == rawWindow.load() && rawObserverPid != 0)
		{
			DWORD sender = 0;
			GetWindowThreadProcessId(reinterpret_cast<HWND>(wParam), &sender);
			const auto& packet = *reinterpret_cast<const COPYDATASTRUCT*>(lParam);
			if (sender == rawObserverPid && packet.dwData == rawPacketId && packet.cbData == sizeof(Event))
			{
				Event event = *static_cast<const Event*>(packet.lpData);
				event.phase = 3;
				{
					const std::lock_guard lock(eventsLock);
					events.push_back(event);
				}
				SetEvent(rawArrived);
				return TRUE;
			}
		}
		if (message == WM_APP + 1)
		{
			const RAWINPUTDEVICE registration{ 1, 6, RIDEV_INPUTSINK, window };
			if (!RegisterRawInputDevices(&registration, 1, sizeof(registration))) rawInputError = GetLastError();
		}
		if (message == WM_KEYUP && wParam == VK_F7 && driverFreePhase.load() == 1)
		{
			driverFreePhase = 2;
			PostMessageW(rawWindow.load(), WM_APP + 1, 0, 0);
			InvalidateRect(window, nullptr, TRUE);
			return 0;
		}
		if (message == WM_PAINT)
		{
			PAINTSTRUCT paint{};
			const auto deviceContext = BeginPaint(window, &paint);
			RECT bounds{};
			GetClientRect(window, &bounds);
			InflateRect(&bounds, -14, -14);
			const auto phase = driverFreePhase.load();
			const wchar_t* instructions = blockedKeyTest
				? L"Blocked key test\r\n\r\n"
				  L"Tap F9 twice on each keyboard.\r\n"
				  L"Then tap F8 once on each keyboard and close the window.\r\n\r\n"
				  L"F9 is blocked only while this test window is focused."
				: phase == 3
				? L"Keyboard hook and Raw Input are running in separate processes.\r\n\r\n"
				  L"Tap F8 once on the keyboard you want to filter.\r\n"
				  L"Alternate F8 between both keyboards several times.\r\n"
				  L"Tap Space on both keyboards, then close the window."
				: phase == 1
				? L"Part 1: Keyboard hook by itself\r\n\r\n"
				  L"Tap Space and F9 twice on each keyboard.\r\n"
				  L"Press F7 to start part 2."
				: phase == 2
				? L"Part 2: Filter keyboard messages in this window\r\n\r\n"
				  L"Tap F8 once on the keyboard you want to filter.\r\n"
				  L"Alternate F8 between both keyboards several times.\r\n"
				  L"Tap Space on both keyboards, then close the window."
				: keyboardOnly
				? L"Keep this window focused.\r\n\r\n"
				  L"1. Tap Space twice on each keyboard.\r\n"
				  L"2. Tap F8 once on the keyboard to select it.\r\n"
				  L"3. Alternate several F8 taps between the two keyboards.\r\n"
				  L"4. Tap F9 twice, then close this window."
				:
				L"While this window is focused:\r\n\r\n"
				L"1. Tap Space and F8 several times, then tap F9 twice.\r\n"
				L"2. Right-click once with the mouse to capture.\r\n"
				L"3. Right-click several times with that mouse and any other pointer.\r\n\r\n"
				L"Clicks are only suppressed in this test window. Close it when done.";
			DrawTextW(deviceContext, instructions, -1, &bounds, DT_TOP | DT_LEFT | DT_WORDBREAK);
			if (selectedMouse.load() != 0 || selectedKeyboard.load() != 0)
			{
				bounds.top = bounds.bottom - 20;
				DrawTextW(deviceContext, (keyboardOnly || phase == 2 || phase == 3) ? L"A keyboard is selected. Try F8 on both keyboards."
					: L"A mouse is selected. Continue with step 3.", -1, &bounds, DT_BOTTOM | DT_SINGLELINE);
			}
			EndPaint(window, &paint);
			return 0;
		}
		const bool keyboardMessage = (message == WM_KEYDOWN || message == WM_KEYUP)
			&& (wParam == VK_F8 || wParam == VK_F9 || wParam == VK_SPACE);
		if (keyboardMessage || message == WM_RBUTTONDOWN || message == WM_RBUTTONUP)
		{
			Event event{};
			event.window = true;
			event.phase = driverFreePhase.load();
			event.control = keyboardMessage ? (wParam == VK_F8 ? F8 : wParam == VK_F9 ? F9 : Space) : RightButton;
			event.down = message == WM_KEYDOWN || message == WM_RBUTTONDOWN;
			event.messageTime = static_cast<DWORD>(GetMessageTime());
			event.arrival = std::chrono::steady_clock::now();
			const std::lock_guard lock(eventsLock);
			events.push_back(event);
		}
		if (message == WM_TIMER && (rawReceiver == nullptr || !IsWindow(testWindow) || !IsWindow(rawReceiver)))
			DestroyWindow(window);
		if (message == WM_DESTROY) PostQuitMessage(0);
		return DefWindowProcW(window, message, wParam, lParam);
	}

	int hookLoop(HANDLE ready)
	{
		MSG message{};
		PeekMessageW(&message, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
		const HINSTANCE instance = GetModuleHandleW(nullptr);
		const auto keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardHook, instance, 0);
		if (keyboard == nullptr) keyboardHookError = GetLastError();
		const auto mouse = SetWindowsHookExW(WH_MOUSE_LL, mouseHook, instance, 0);
		if (mouse == nullptr) mouseHookError = GetLastError();
		SetEvent(ready);
		while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
		if (keyboard != nullptr) UnhookWindowsHookEx(keyboard);
		if (mouse != nullptr) UnhookWindowsHookEx(mouse);
		return keyboard != nullptr && mouse != nullptr ? 0 : 1;
	}

	void rawInputLoop(HANDLE ready)
	{
		const auto sink = CreateWindowExW(0, L"ChataigneInputTimingProbe", L"", 0,
			0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
		if (sink == nullptr) rawInputError = GetLastError();
		else if (driverFreePhase.load() == 0)
		{
			const RAWINPUTDEVICE registration{ 1, 6, RIDEV_INPUTSINK, sink };
			if (!RegisterRawInputDevices(&registration, 1, sizeof(registration))) rawInputError = GetLastError();
		}
		rawWindow = sink;
		SetEvent(ready);
		if (sink != nullptr)
		{
			MSG message{};
			while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
			DestroyWindow(sink);
		}
	}

	int observeRawInput()
	{
		const auto sink = CreateWindowExW(0, L"ChataigneInputTimingProbe", L"", 0,
			0, 0, 0, 0, HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
		if (sink == nullptr) return 1;
		rawWindow = sink;
		const RAWINPUTDEVICE registration{ 1, 6, RIDEV_INPUTSINK, sink };
		if (!RegisterRawInputDevices(&registration, 1, sizeof(registration))) return 2;
		SetTimer(sink, 1, 250, nullptr);
		MSG message{};
		while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
		return 0;
	}

	HANDLE startRawObserver()
	{
		WCHAR executable[MAX_PATH]{};
		const DWORD length = GetModuleFileNameW(nullptr, executable, MAX_PATH);
		if (length == 0 || length == MAX_PATH) return nullptr;
		std::wstring command = std::wstring(L"\"") + executable + L"\" --raw-observer "
			+ std::to_wstring(reinterpret_cast<UINT_PTR>(rawWindow.load())) + L" "
			+ std::to_wstring(reinterpret_cast<UINT_PTR>(testWindow));
		STARTUPINFOW startup{};
		startup.cb = sizeof(startup);
		PROCESS_INFORMATION process{};
		if (!CreateProcessW(executable, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process))
			return nullptr;
		rawObserverPid = process.dwProcessId;
		CloseHandle(process.hThread);
		return process.hProcess;
	}
}

int wmain(int argc, wchar_t** argv)
{
	const wchar_t* output = argc >= 2 ? argv[1] : L"input-timing.csv";
	keyboardOnly = argc >= 3 && std::wcscmp(argv[2], L"--keyboard") == 0;
	if (argc >= 3 && std::wcscmp(argv[2], L"--driver-free") == 0) driverFreePhase = 1;
	blockedKeyTest = argc >= 3 && std::wcscmp(argv[2], L"--split-block") == 0;
	if (blockedKeyTest || (argc >= 3 && std::wcscmp(argv[2], L"--split") == 0))
	{
		keyboardOnly = true;
		driverFreePhase = 3;
	}
	rawArrived = CreateEventW(nullptr, FALSE, FALSE, nullptr);
	const auto hookReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (rawArrived == nullptr || hookReady == nullptr) return 1;
	events.reserve(512);

	WNDCLASSW type{};
	type.hInstance = GetModuleHandleW(nullptr);
	type.lpfnWndProc = windowProc;
	type.lpszClassName = L"ChataigneInputTimingProbe";
	type.hCursor = LoadCursorW(nullptr, IDC_ARROW);
	type.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
	if (!RegisterClassW(&type)) return 2;
	if (argc == 4 && std::wcscmp(argv[1], L"--raw-observer") == 0)
	{
		rawReceiver = reinterpret_cast<HWND>(std::wcstoull(argv[2], nullptr, 10));
		testWindow = reinterpret_cast<HWND>(std::wcstoull(argv[3], nullptr, 10));
		if (!IsWindow(rawReceiver) || !IsWindow(testWindow)) return 3;
		return observeRawInput();
	}
	testWindow = CreateWindowExW(WS_EX_TOPMOST, type.lpszClassName, L"Chataigne input timing test",
		WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 590, 225, nullptr, nullptr, type.hInstance, nullptr);
	if (testWindow == nullptr) return 3;
	int hookStatus = 0;
	HHOOK keyboard = nullptr;
	HHOOK queued = nullptr;
	std::thread worker;
	if (keyboardOnly || driverFreePhase.load() == 1)
	{
		worker = std::thread([&] { rawInputLoop(hookReady); });
		keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, keyboardHook, type.hInstance, 0);
		if (keyboard == nullptr) keyboardHookError = GetLastError();
		if (driverFreePhase.load() == 1)
		{
			queued = SetWindowsHookExW(WH_GETMESSAGE, queueHook, nullptr, GetCurrentThreadId());
			if (queued == nullptr) queueHookError = GetLastError();
		}
	}
	else
	{
		const RAWINPUTDEVICE registrations[] = { { 1, 6, 0, testWindow }, { 1, 2, 0, testWindow } };
		if (!RegisterRawInputDevices(registrations, 2, sizeof(RAWINPUTDEVICE))) return 4;
		worker = std::thread([&] { hookStatus = hookLoop(hookReady); });
	}
	WaitForSingleObject(hookReady, INFINITE);
	CloseHandle(hookReady);
	HANDLE observer = nullptr;
	if (driverFreePhase.load() == 3)
	{
		observer = startRawObserver();
		if (observer == nullptr) MessageBoxW(testWindow, L"Could not start the separate Raw Input observer.", L"Input timing test", MB_OK);
	}
	ShowWindow(testWindow, SW_SHOW);
	SetWindowPos(testWindow, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
	SetTimer(testWindow, 1, driverFreePhase.load() == 1 ? 180000 : 120000, nullptr);
	MSG message{};
	while (GetMessageW(&message, nullptr, 0, 0) > 0)
	{
		TranslateMessage(&message);
		DispatchMessageW(&message);
	}
	if (keyboard != nullptr) UnhookWindowsHookEx(keyboard);
	if (queued != nullptr) UnhookWindowsHookEx(queued);
	PostThreadMessageW(GetThreadId(worker.native_handle()), WM_QUIT, 0, 0);
	worker.join();
	if (observer != nullptr)
	{
		WaitForSingleObject(observer, 1000);
		CloseHandle(observer);
	}
	CloseHandle(rawArrived);

	std::ofstream csv(output);
	csv << "channel,control,down,os_ms,arrival_us,hook_return_us,device,injected,blocked,device_known_at_hook,phase\n";
	auto micros = [](auto time) { return std::chrono::duration_cast<std::chrono::microseconds>(time - start).count(); };
	for (const Event& e : events)
	{
		constexpr const char* names[] = { "F8", "F9", "Space", "RightButton" };
		csv << (e.queued ? "queue" : e.hook ? "hook" : e.window ? "window" : "raw") << ',' << names[e.control] << ',' << e.down << ',' << e.messageTime << ','
			<< micros(e.arrival) << ',' << (e.hook ? micros(e.hookReturn) : 0) << ',' << e.device << ','
			<< e.injected << ',' << e.blocked << ',' << e.deviceKnownAtHook << ',' << e.phase << '\n';
	}
	csv << "# keyboard_hook_error=" << keyboardHookError << " mouse_hook_error=" << mouseHookError
		<< " raw_input_error=" << rawInputError << " queue_hook_error=" << queueHookError << " keyboard_callbacks=" << keyboardCallbacks
		<< " focused_keyboard_callbacks=" << focusedKeyboardCallbacks << " selected_mouse=" << selectedMouse.load()
		<< " selected_keyboard=" << selectedKeyboard.load() << '\n';
	return csv && hookStatus == 0 && keyboardHookError == 0 && rawInputError == 0 && queueHookError == 0 ? 0 : 5;
}
