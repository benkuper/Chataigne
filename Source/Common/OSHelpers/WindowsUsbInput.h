#pragma once

#include <cfgmgr32.h>
#include <shellapi.h>
#include <array>
#include <atomic>
#include <thread>

#pragma comment(lib, "cfgmgr32.lib")
#pragma comment(lib, "shell32.lib")

namespace windowsUsbInput
{
	using Bytes = std::vector<uint8_t>;
	using Event = KeyboardMouseInput::Event;

	inline File executable()
	{
		WCHAR path[MAX_PATH]{};
		if (!GetEnvironmentVariableW(L"ProgramFiles", path, MAX_PATH)) return {};
		return File(String(path)).getChildFile("usbipd-win").getChildFile("usbipd.exe");
	}

	inline String parentUsbInstance(const String& hidPath)
	{
		auto id = hidPath.fromFirstOccurrenceOf("?", false, false).trimCharactersAtStart("\\")
			.upToFirstOccurrenceOf("#{", false, false).replaceCharacter('#', '\\');
		DEVINST node = 0;
		if (CM_Locate_DevNodeW(&node, const_cast<wchar_t*>(id.toWideCharPointer()), CM_LOCATE_DEVNODE_NORMAL) != CR_SUCCESS)
			return {};
		for (int depth = 0; depth < 8; ++depth)
		{
			WCHAR path[MAX_DEVICE_ID_LEN]{};
			if (CM_Get_Device_IDW(node, path, MAX_DEVICE_ID_LEN, 0) != CR_SUCCESS) return {};
			const String candidate(path);
			if (candidate.startsWithIgnoreCase("USB\\VID_") && !candidate.upToLastOccurrenceOf("\\", false, false).containsIgnoreCase("&MI_"))
				return candidate;
			DEVINST parent = 0;
			if (CM_Get_Parent(&parent, node, 0) != CR_SUCCESS) return {};
			node = parent;
		}
		return {};
	}

	inline bool isPresenterReceiver(const String& instance)
	{
		// Logitech R500/R500s and Spotlight presentation receivers. Their mouse
		// interface does not prevent us from reading the boot keyboard interface.
		const auto hardwareId = instance.upToLastOccurrenceOf("\\", false, false);
		return hardwareId.equalsIgnoreCase("USB\\VID_046D&PID_C540")
			|| hardwareId.equalsIgnoreCase("USB\\VID_046D&PID_C53E");
	}

	inline HANDLE elevate(const File& program, const String& arguments)
	{
		SHELLEXECUTEINFOW request{};
		request.cbSize = sizeof(request);
		request.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
		request.lpVerb = L"runas";
		const auto path = program.getFullPathName();
		request.lpFile = path.toWideCharPointer();
		request.lpParameters = arguments.toWideCharPointer();
		request.nShow = SW_HIDE;
		return ShellExecuteExW(&request) ? request.hProcess : nullptr;
	}

	inline File systemExecutable(const String& name)
	{
		WCHAR path[MAX_PATH]{};
		if (!GetSystemDirectoryW(path, MAX_PATH)) return {};
		return File(String(path)).getChildFile(name);
	}

	inline String pshString(const String& value)
	{
		// Encode data separately so a USB serial number or path cannot become PowerShell code.
		const auto utf8 = value.toUTF8();
		const auto encoded = Base64::toBase64(utf8.getAddress(), value.getNumBytesAsUTF8());
		return "[Text.Encoding]::UTF8.GetString([Convert]::FromBase64String('" + encoded + "'))";
	}

	inline HANDLE elevatePowerShell(const String& script)
	{
		std::vector<wchar_t> utf16(static_cast<size_t>(script.length()) * 2 + 1);
		script.copyToUTF16(reinterpret_cast<CharPointer_UTF16::CharType*>(utf16.data()), utf16.size() * sizeof(wchar_t));
		const auto encoded = Base64::toBase64(utf16.data(), wcslen(utf16.data()) * sizeof(wchar_t));
		return elevate(systemExecutable("WindowsPowerShell/v1.0/powershell.exe"),
			"-NoProfile -NonInteractive -EncodedCommand " + encoded);
	}

	inline String install()
	{
		SYSTEM_INFO info{};
		GetNativeSystemInfo(&info);
		const bool arm = info.wProcessorArchitecture == PROCESSOR_ARCHITECTURE_ARM64;
		if (!arm && info.wProcessorArchitecture != PROCESSOR_ARCHITECTURE_AMD64)
			return "This Windows architecture is unsupported by usbipd-win.";
		const String name = arm ? "usbipd-win_5.3.0_arm64.msi" : "usbipd-win_5.3.0_x64.msi";
		const auto expected = arm ? "efd7c4eb99b144c1623e616064a7b262f83d0994b0d7fde16c95d4b07528b24d"
			: "1c984914aec944de19b64eff232421439629699f8138e3ddc29301175bc6d938";
		const auto file = File::getSpecialLocation(File::tempDirectory).getNonexistentChildFile("chataigne-usbipd", ".msi");
		const URL url("https://github.com/dorssel/usbipd-win/releases/download/v5.3.0/" + name);
		auto download = url.createInputStream(URL::InputStreamOptions(URL::ParameterHandling::inAddress).withConnectionTimeoutMs(15000));
		bool downloaded = false;
		{
			FileOutputStream output(file);
			downloaded = download != nullptr && output.openedOk() && output.writeFromInputStream(*download, 8 * 1024 * 1024) > 0;
		}
		if (!downloaded || !juce::SHA256(file).toHexString().equalsIgnoreCase(expected))
		{
			file.deleteFile();
			return downloaded ? "The installer did not match the published SHA-256 hash." : "Could not download usbipd-win.";
		}
		const auto process = elevatePowerShell("$ErrorActionPreference='Stop'; $file=" + pshString(file.getFullPathName())
			+ "; if ((Get-FileHash -LiteralPath $file -Algorithm SHA256).Hash -ne '" + expected
			+ "' -or (Get-AuthenticodeSignature -LiteralPath $file).Status -ne 'Valid') { exit 13 }; "
			"$installer=Join-Path ([Environment]::SystemDirectory) 'msiexec.exe'; "
			"$process=Start-Process -FilePath $installer -ArgumentList ('/i \"' + $file + '\" /quiet /norestart') "
			"-WindowStyle Hidden -Wait -PassThru; exit $process.ExitCode");
		DWORD result = ERROR_CANCELLED;
		if (process != nullptr)
		{
			WaitForSingleObject(process, INFINITE);
			GetExitCodeProcess(process, &result);
			CloseHandle(process);
		}
		file.deleteFile();
		if (result == ERROR_SUCCESS_REBOOT_REQUIRED) return "Restart Windows to finish installing usbipd-win.";
		if (result != ERROR_SUCCESS) return "usbipd-win installation did not complete (Windows error " + String((int64)result) + ").";
		return {};
	}

	inline void append32(Bytes& data, uint32_t value)
	{
		for (int shift = 24; shift >= 0; shift -= 8) data.push_back(static_cast<uint8_t>(value >> shift));
	}

	inline uint32_t get32(const Bytes& data, size_t offset)
	{
		return (uint32_t(data[offset]) << 24) | (uint32_t(data[offset + 1]) << 16)
			| (uint32_t(data[offset + 2]) << 8) | uint32_t(data[offset + 3]);
	}

	inline unsigned get16LE(const Bytes& data, size_t offset)
	{
		return data[offset] | (unsigned(data[offset + 1]) << 8);
	}

	struct Endpoint
	{
		int interfaceNumber = -1;
		unsigned address = 0, packetSize = 0, reportLength = 0;
	};

	inline Endpoint findBootInputEndpoint(const Bytes& config, bool keyboard, const String& instance)
	{
		Endpoint selected, current;
		unsigned inputInterfaces = 0, matchingInterfaces = 0;
		for (size_t offset = 0; offset + 2 <= config.size();)
		{
			const auto size = config[offset];
			const auto kind = config[offset + 1];
			if (size < 2 || offset + size > config.size()) return {};
			if (kind == 4 && size >= 9)
			{
				current = {};
				if (config[offset + 3] == 0 && config[offset + 5] == 3 && config[offset + 6] == 1)
				{
					const auto protocol = config[offset + 7];
					if (protocol == 1 || protocol == 2) ++inputInterfaces;
					if (protocol == (keyboard ? 1 : 2))
					{
						++matchingInterfaces;
						current.interfaceNumber = config[offset + 2];
					}
				}
			}
			else if (current.interfaceNumber != -1 && kind == 0x21 && size >= 9 && config[offset + 6] == 0x22)
				current.reportLength = get16LE(config, offset + 7);
			else if (current.interfaceNumber != -1 && kind == 5 && size >= 7 && (config[offset + 2] & 0x80) && (config[offset + 3] & 3) == 3)
			{
				current.address = config[offset + 2] & 0x0f;
				current.packetSize = get16LE(config, offset + 4) & 0x07ff;
				selected = current;
			}
			offset += size;
		}
		const bool allowPresenter = keyboard && isPresenterReceiver(instance);
		if (matchingInterfaces != 1 || (!allowPresenter && inputInterfaces != 1)
			|| selected.address == 0 || selected.packetSize == 0 || selected.packetSize > 1024) return {};
		return selected;
	}

	class Device
	{
	public:
		explicit Device(const std::atomic<bool>& stop) : stopping(stop) {}

		bool connect(const String& bus, const String& instance)
		{
			if (!socket.connect("127.0.0.1", 3240, 1000)) return false;
			Bytes request(40, 0);
			request[0] = 1;
			request[1] = 0x11;
			request[2] = 0x80;
			request[3] = 3;
			const auto ascii = bus.toStdString();
			if (ascii.empty() || ascii.size() >= 32) return false;
			std::copy(ascii.begin(), ascii.end(), request.begin() + 8);
			Bytes header(8), description(312);
			if (!send(request) || !read(header) || get32(header, 0) != 0x01110003 || get32(header, 4) != 0 || !read(description))
				return false;
			const auto vid = static_cast<unsigned>(instance.fromFirstOccurrenceOf("VID_", false, true).substring(0, 4).getHexValue32());
			const auto pid = static_cast<unsigned>(instance.fromFirstOccurrenceOf("PID_", false, true).substring(0, 4).getHexValue32());
			if (((unsigned(description[300]) << 8) | description[301]) != vid
				|| ((unsigned(description[302]) << 8) | description[303]) != pid) return false;
			id = (get32(description, 288) << 16) | get32(description, 292);
			return true;
		}

		Endpoint findEndpoint(bool keyboard, const String& instance)
		{
			Bytes config(9);
			if (!control(0x80, 6, 0x0200, 0, config) || config.size() != 9) return {};
			const auto length = get16LE(config, 2);
			if (length < 9 || length > 16384) return {};
			config.resize(length);
			if (!control(0x80, 6, 0x0200, 0, config) || config.size() < 9) return {};

			const auto selected = findBootInputEndpoint(config, keyboard, instance);
			if (selected.address == 0) return {};
			Bytes empty;
			if (!control(0, 9, config[5], 0, empty) || !control(0x21, 0x0b, keyboard ? 0 : 1, selected.interfaceNumber, empty)) return {};
			return selected;
		}

		bool control(unsigned type, unsigned request, unsigned value, unsigned index, Bytes& data)
		{
			const auto length = static_cast<unsigned>(data.size());
			const std::array<uint8_t, 8> setup{ static_cast<uint8_t>(type), static_cast<uint8_t>(request),
				static_cast<uint8_t>(value), static_cast<uint8_t>(value >> 8), static_cast<uint8_t>(index), static_cast<uint8_t>(index >> 8),
				static_cast<uint8_t>(length), static_cast<uint8_t>(length >> 8) };
			return transfer(0, (type & 0x80) != 0, data, setup, 2000);
		}

		bool interrupt(const Endpoint& endpoint, Bytes& data)
		{
			data.resize(endpoint.packetSize);
			return transfer(endpoint.address, true, data, {}, 0);
		}

	private:
		bool send(const Bytes& data)
		{
			size_t offset = 0;
			while (!stopping && offset < data.size())
			{
				const auto written = socket.write(data.data() + offset, static_cast<int>(data.size() - offset));
				if (written <= 0) return false;
				offset += written;
			}
			return offset == data.size();
		}

		bool read(Bytes& data, uint32 timeout = 2000)
		{
			const auto started = Time::getMillisecondCounter();
			size_t offset = 0;
			while (!stopping && offset < data.size())
			{
				const auto ready = socket.waitUntilReady(true, 50);
				if (ready < 0 || (timeout != 0 && Time::getMillisecondCounter() - started >= timeout)) return false;
				if (ready == 0) continue;
				const auto length = socket.read(data.data() + offset, static_cast<int>(data.size() - offset), false);
				if (length <= 0) return false;
				offset += length;
			}
			return offset == data.size();
		}

		bool transfer(unsigned endpoint, bool input, Bytes& data, const std::array<uint8_t, 8>& setup, uint32 timeout)
		{
			Bytes request;
			request.reserve(48);
			for (auto field : { 1u, ++sequence, id, input ? 1u : 0u, endpoint, 0u,
				static_cast<uint32_t>(data.size()), 0u, 0u, 0u }) append32(request, field);
			request.insert(request.end(), setup.begin(), setup.end());
			Bytes response(48);
			if (!send(request) || !read(response, timeout) || get32(response, 0) != 3 || get32(response, 4) != sequence
				|| get32(response, 20) != 0) return false;
			if (!input) return true;
			const auto received = get32(response, 24);
			if (received > data.size()) return false;
			data.resize(received);
			return read(data, 2000);
		}

		const std::atomic<bool>& stopping;
		StreamingSocket socket;
		uint32_t sequence = 0, id = 0;
	};

	inline int virtualKey(unsigned usage)
	{
		constexpr int letters[] = { 0x1e, 0x30, 0x2e, 0x20, 0x12, 0x21, 0x22, 0x23, 0x17, 0x24, 0x25, 0x26, 0x32,
			0x31, 0x18, 0x19, 0x10, 0x13, 0x1f, 0x14, 0x16, 0x2f, 0x11, 0x2d, 0x15, 0x2c };
		constexpr int punctuation[] = { 0x0c, 0x0d, 0x1a, 0x1b, 0x2b, 0x2b, 0x27, 0x28, 0x29, 0x33, 0x34, 0x35 };
		constexpr int editing[] = { VK_INSERT, VK_HOME, VK_PRIOR, VK_DELETE, VK_END, VK_NEXT, VK_RIGHT, VK_LEFT, VK_DOWN, VK_UP };
		constexpr int modifiers[] = { VK_LCONTROL, VK_LSHIFT, VK_LMENU, VK_LWIN, VK_RCONTROL, VK_RSHIFT, VK_RMENU, VK_RWIN };
		const auto mapped = [](unsigned scan) { return static_cast<int>(MapVirtualKeyW(scan, MAPVK_VSC_TO_VK_EX)); };
		if (usage >= 4 && usage <= 29) return mapped(letters[usage - 4]);
		if (usage >= 30 && usage <= 39) return mapped(usage - 28);
		if (usage >= 45 && usage <= 56) return mapped(punctuation[usage - 45]);
		if (usage >= 58 && usage <= 69) return VK_F1 + (int)usage - 58;
		if (usage >= 73 && usage <= 82) return editing[usage - 73];
		if (usage >= 89 && usage <= 97) return VK_NUMPAD1 + (int)usage - 89;
		if (usage >= 104 && usage <= 115) return VK_F13 + (int)usage - 104;
		if (usage >= 224 && usage <= 231) return modifiers[usage - 224];
		switch (usage)
		{
		case 40: case 88: return VK_RETURN;
		case 41: return VK_ESCAPE;
		case 42: return VK_BACK;
		case 43: return VK_TAB;
		case 44: return VK_SPACE;
		case 57: return VK_CAPITAL;
		case 70: return VK_SNAPSHOT;
		case 71: return VK_SCROLL;
		case 72: return VK_PAUSE;
		case 83: return VK_NUMLOCK;
		case 84: return VK_DIVIDE;
		case 85: return VK_MULTIPLY;
		case 86: return VK_SUBTRACT;
		case 87: return VK_ADD;
		case 98: return VK_NUMPAD0;
		case 99: return VK_DECIMAL;
		case 100: return mapped(0x56);
		case 101: return VK_APPS;
		default: return 0;
		}
	}

	class BootKeyboard
	{
	public:
		template<typename Receive>
		void read(const Bytes& data, Receive receive)
		{
			if (data.size() != 8 || std::any_of(data.begin() + 2, data.end(), [](auto code) { return code > 0 && code <= 3; })) return;
			std::array<bool, 256> current{};
			for (unsigned bit = 0; bit < 8; ++bit) current[224 + bit] = (data[0] & (1u << bit)) != 0;
			for (size_t i = 2; i < 8; ++i) if (data[i] != 0) current[data[i]] = true;
			for (unsigned i = 0; i < current.size(); ++i)
				if (current[i] != previous[i])
					if (const auto code = virtualKey(i)) receive({ Event::key, code, current[i] });
			previous = current;
		}

	private:
		std::array<bool, 256> previous{};
	};

	class MouseReport
	{
		struct Field
		{
			unsigned report, offset, size, usage;
			bool signedValue;
		};

	public:
		bool parse(const Bytes& descriptor)
		{
			struct Globals { unsigned page = 0, size = 0, count = 0, report = 0; bool signedValue = false; };
			Globals g;
			std::vector<Globals> stack;
			std::vector<unsigned> usages;
			std::array<unsigned, 256> offsets{};
			unsigned minimum = 0, maximum = 0;
			for (size_t pos = 0; pos < descriptor.size();)
			{
				const auto prefix = descriptor[pos++];
				const unsigned size = (prefix & 3) == 3 ? 4 : prefix & 3;
				if (prefix == 0xfe || pos + size > descriptor.size()) return false;
				unsigned value = 0;
				for (unsigned i = 0; i < size; ++i) value |= unsigned(descriptor[pos++]) << (8 * i);
				const bool negative = size != 0 && (value & (1u << (size * 8 - 1))) != 0;
				const auto usage = size == 4 ? value : (g.page << 16) | value;
				switch (prefix & 0xfc)
				{
				case 0x04: g.page = value; break;
				case 0x14: g.signedValue = negative; break;
				case 0x74: g.size = value; break;
				case 0x84: if (value == 0 || value > 255) return false; g.report = value; hasReportIds = true; break;
				case 0x94: g.count = value; break;
				case 0xa4: stack.push_back(g); break;
				case 0xb4: if (stack.empty()) return false; g = stack.back(); stack.pop_back(); break;
				case 0x08: usages.push_back(usage); break;
				case 0x18: minimum = usage; break;
				case 0x28: maximum = usage; break;
				case 0x80:
					if (g.size > 32 || g.count > 1024 || offsets[g.report] + g.size * g.count > 8192) return false;
					if (g.size != 0 && (value & 3) == 2)
					{
						for (unsigned i = 0; i < g.count; ++i)
						{
							const auto fieldUsage = i < usages.size() ? usages[i] : (minimum && maximum >= minimum && i <= maximum - minimum ? minimum + i : 0);
							const bool button = fieldUsage >= 0x90001 && fieldUsage <= 0x90005;
							const bool relative = (value & 4) != 0 &&
								(fieldUsage == 0x10030 || fieldUsage == 0x10031 || fieldUsage == 0x10038 || fieldUsage == 0xc0238);
							if (button || relative)
								fields.push_back({ g.report, offsets[g.report] + i * g.size, g.size, fieldUsage, g.signedValue });
						}
					}
					offsets[g.report] += g.count * g.size;
					break;
				default: break;
				}
				if ((prefix & 0x0c) == 0) { usages.clear(); minimum = maximum = 0; }
			}
			return std::any_of(fields.begin(), fields.end(), [](const auto& field) { return field.usage == 0x10030; })
				&& std::any_of(fields.begin(), fields.end(), [](const auto& field) { return field.usage == 0x10031; });
		}

		template<typename Receive>
		void read(const Bytes& data, Receive receive)
		{
			if (data.empty()) return;
			const unsigned report = hasReportIds ? data[0] : 0;
			const unsigned base = hasReportIds ? 8 : 0;
			Point<float> movement;
			for (const auto& field : fields)
			{
				const auto start = base + field.offset;
				if (field.report != report || start + field.size > data.size() * 8) continue;
				uint32_t bits = 0;
				for (unsigned i = 0; i < field.size; ++i)
					bits |= uint32_t((data[(start + i) / 8] >> ((start + i) % 8)) & 1) << i;
				if (field.signedValue && field.size < 32 && (bits & (1u << (field.size - 1))))
					bits |= ~0u << field.size;
				const auto value = static_cast<int32_t>(bits);
				if (field.usage == 0x10030) movement.x += static_cast<float>(value);
				else if (field.usage == 0x10031) movement.y += static_cast<float>(value);
				else if (field.usage == 0x10038 || field.usage == 0xc0238)
				{
					if (value != 0) receive({ Event::wheel, 0, false, static_cast<float>(value), field.usage == 0xc0238 });
				}
				else
				{
					const auto button = field.usage - 0x90001;
					const bool pressed = value != 0;
					if (pressed != buttons[button]) receive({ Event::button, static_cast<int>(button), pressed });
					buttons[button] = pressed;
				}
			}
			if (!movement.isOrigin())
			{
				Event event{ Event::move };
				event.position = movement;
				receive(event);
			}
		}

	private:
		std::vector<Field> fields;
		std::array<bool, 5> buttons{};
		bool hasReportIds = false;
	};

	// Keep the administrator operation limited to sharing this exact device for
	// the life of the requesting process. Closing capture closes the socket first.
	inline HANDLE startShare(const String& instance, const String& bus, const String& name)
	{
		const String script = "$ErrorActionPreference='Stop'; "
			"$instance=" + pshString(instance) + "; $bus=" + pshString(bus) + "; $name=" + pshString(name) + R"ps(;
$usb = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'usbipd-win\usbipd.exe'
$end = [Threading.EventWaitHandle]::OpenExisting($name + '-end')
$ready = [Threading.EventWaitHandle]::OpenExisting($name + '-ready')
$app = [Diagnostics.Process]::GetProcessById()ps" + String((int64)GetCurrentProcessId()) + R"ps()
$shared = $false
try {
    $state = (& $usb state | ConvertFrom-Json).Devices
    $device = @($state | Where-Object { $_.InstanceId -eq $instance -and $_.BusId -eq $bus })
    if ($device.Count -ne 1 -or $device[0].PersistedGuid -or $end.WaitOne(0) -or $app.HasExited) { exit 2 }
    $rules = @(Get-NetFirewallRule -DisplayName 'usbipd' -ErrorAction SilentlyContinue | Where-Object Enabled -eq True)
    if ($rules.Count) {
        if ($state | Where-Object PersistedGuid) { exit 3 }
        $rules | Disable-NetFirewallRule
    }
    & $usb bind --busid $bus
    if ($LASTEXITCODE -ne 0) { exit 4 }
    $shared = $true
    $ready.Set() | Out-Null
    while (!$end.WaitOne(200) -and !$app.HasExited) {}
} finally {
    if ($shared) {
        $device = @((& $usb state | ConvertFrom-Json).Devices | Where-Object { $_.InstanceId -eq $instance -and $_.PersistedGuid })
        if ($device.Count -eq 1) { & $usb unbind --guid $device[0].PersistedGuid }
    }
}
)ps";
		return elevatePowerShell(script);
	}

	inline String busFor(const String& instance)
	{
		ChildProcess child;
		if (!child.start({ executable().getFullPathName(), "state" }, ChildProcess::wantStdOut)) return {};
		const auto state = JSON::parse(child.readAllProcessOutput());
		const auto list = state.getProperty("Devices", {});
		if (const auto* devices = list.getArray())
			for (const auto& device : *devices)
				if (device.getProperty("InstanceId", {}).toString().equalsIgnoreCase(instance))
				{
					const auto bus = device.getProperty("BusId", {}).toString();
					return bus.containsOnly("0123456789-") ? bus : String();
				}
		return {};
	}

	class Capture
	{
	public:
		Capture(String instance, bool keyboard)
			: worker([this, instance = std::move(instance), keyboard] { run(instance, keyboard); })
		{
		}

		~Capture()
		{
			stop();
			worker.join();
		}

		void stop() { stopping = true; }
		bool isStopped() const { return stopped; }
		bool isActive() const { return active; }
		const String& getError() const { jassert(stopped); return error; }

		std::vector<Event> takeEvents()
		{
			const ScopedLock lock(eventsLock);
			std::vector<Event> result;
			result.swap(events);
			return result;
		}

	private:
		struct Handle
		{
			HANDLE value = nullptr;
			~Handle() { if (value != nullptr) CloseHandle(value); }
		};

		void run(const String& instance, bool keyboard)
		{
			error = capture(instance, keyboard);
			active = false;
			stopped = true;
		}

		String capture(const String& instance, bool keyboard)
		{
			const auto bus = busFor(instance);
			if (bus.isEmpty()) return "The selected USB device is unavailable in usbipd-win.";
			if (stopping) return {};
			const auto name = "Local\\ChataigneUsbInput-" + Uuid().toString();
			Handle end{ CreateEventW(nullptr, TRUE, FALSE, (name + "-end").toWideCharPointer()) };
			Handle ready{ CreateEventW(nullptr, TRUE, FALSE, (name + "-ready").toWideCharPointer()) };
			if (end.value == nullptr || ready.value == nullptr) return "Could not create the USB capture session.";
			Handle process{ startShare(instance, bus, name) };
			if (process.value == nullptr) return "Administrator approval is required to share the selected USB device.";
			const HANDLE handles[]{ ready.value, process.value };
			DWORD result;
			do { result = WaitForMultipleObjects(2, handles, FALSE, 50); } while (result == WAIT_TIMEOUT && !stopping);
			String failure;
			if (result == WAIT_OBJECT_0 && !stopping)
				failure = receiveReports(bus, instance, keyboard);
			else if (!stopping)
			{
				DWORD exitCode = 0;
				GetExitCodeProcess(process.value, &exitCode);
				if (exitCode == 2) failure = "The selected USB device is already shared or its connection changed.";
				else if (exitCode == 3) failure = "USB/IP has other shares and allows network connections. Disable its inbound firewall rule before capturing input.";
				else failure = "usbipd-win could not share the selected USB device.";
			}
			active = false;
			SetEvent(end.value);
			WaitForSingleObject(process.value, 5000);
			return stopping ? String() : failure;
		}

		String receiveReports(const String& bus, const String& instance, bool keyboard)
		{
			Device device(stopping);
			if (!device.connect(bus, instance)) return "usbipd-win could not take control of this USB device.";
			const auto endpoint = device.findEndpoint(keyboard, instance);
			if (endpoint.address == 0) return "Capture requires a USB boot keyboard or relative USB boot mouse.";
			BootKeyboard keys;
			MouseReport mouse;
			if (!keyboard)
			{
				if (endpoint.reportLength == 0 || endpoint.reportLength > 4096) return "The mouse did not provide a HID report descriptor.";
				Bytes descriptor(endpoint.reportLength);
				if (!device.control(0x81, 6, 0x2200, endpoint.interfaceNumber, descriptor) || !mouse.parse(descriptor))
					return "The mouse uses an unsupported HID report format.";
			}
			active = true;
			auto receive = [&](const Event& event)
			{
				const ScopedLock lock(eventsLock);
				if (events.size() < 4096) events.push_back(event);
				else stopping = true;
			};
			Bytes report;
			while (!stopping && device.interrupt(endpoint, report))
			{
				if (keyboard) keys.read(report, receive);
				else mouse.read(report, receive);
			}
			return "USB capture ended because the device stopped responding.";
		}

		std::atomic<bool> stopping{ false }, stopped{ false }, active{ false };
		CriticalSection eventsLock;
		std::vector<Event> events;
		String error;
		std::thread worker;
	};
}
