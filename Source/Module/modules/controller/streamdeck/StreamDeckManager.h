/*
  ==============================================================================

    StreamDeckManager.h
    Created: 23 Nov 2019 2:48:42am
    Author:  bkupe

  ==============================================================================
*/

#pragma once

class StreamDeckManager :
	public Timer
{
public:
	juce_DeclareSingleton(StreamDeckManager, true)

	StreamDeckManager();
	~StreamDeckManager();

	const int vid = 4057;
	
	enum StreamDeckPID { PID_MINI = 0x63, PID_V1 = 0x60, PID_V2 = 0x6D, PID_MK2 = 0x80, PID_XL = 0x6C, PID_XL_V2 = 0x8F, PID_PLUS_XL = 0xC6, PID_PEDAL = 0x86 };

	OwnedArray<StreamDeck> devices;
	StringArray ignoredDevicePaths; // other Elgato HID devices (e.g. Facecam), logged once instead of every check

	static bool isSupportedPID(int pid);
	void checkDevices();
	StreamDeck* getItemWithSerial(StringRef serial);
	StreamDeck* openDevice(hid_device_info* deviceInfo);
	static StreamDeck* createDevice(StreamDeck::Model model, StreamDeckTransport* transport, const String& serial);

	// Decks behind an Elgato Network Dock can't be enumerated like USB ones (the dock
	// doesn't say which model is plugged in, as far as we know), so the module opens them by host
	static String getNetworkSerial(const String& host) { return "dock:" + host; }
	StreamDeck* openNetworkDevice(const String& host, StreamDeck::Model model);
	void closeNetworkDevice(StreamDeck* device);

	virtual void timerCallback() override;

	class StreamDeckManagerListener
	{
	public:
		virtual ~StreamDeckManagerListener() {}
		virtual void deviceAdded(StreamDeck *) = 0;
		virtual void deviceRemoved(StreamDeck *) = 0;

	};

	ListenerList<StreamDeckManagerListener> deviceManagerListeners;
	void addStreamDeckManagerListener(StreamDeckManagerListener* newListener) { deviceManagerListeners.add(newListener); }
	void removeStreamDeckManagerListener(StreamDeckManagerListener* listener) { deviceManagerListeners.remove(listener); }


	class StreamDeckManagerEvent
	{
	public:
		enum Type { DEVICES_CHANGED };
		StreamDeckManagerEvent(Type type) : type(type) {}
		Type type;
	};

	QueuedNotifier<StreamDeckManagerEvent> queuedNotifier;
	typedef QueuedNotifier<StreamDeckManagerEvent>::Listener AsyncListener;
	void addAsyncManagerListener(AsyncListener* newListener) { queuedNotifier.addListener(newListener); }
	void addAsyncCoalescedManagerListener(AsyncListener* newListener) { queuedNotifier.addAsyncCoalescedListener(newListener); }
	void removeAsyncManagerListener(AsyncListener* listener) { queuedNotifier.removeListener(listener); }
};