/*
  ==============================================================================

    StreamDeckManager.cpp
    Created: 23 Nov 2019 2:48:42am
    Author:  bkupe

  ==============================================================================
*/

juce_ImplementSingleton(StreamDeckManager)

StreamDeckManager::StreamDeckManager() :
	queuedNotifier(100)
{
	checkDevices();
	startTimerHz(1);
}

StreamDeckManager::~StreamDeckManager()
{
	for (auto& d : devices) d->stopThread(2000);
}

void StreamDeckManager::checkDevices()
{
	//if (!shouldCheck) return;

	bool changed = false;
	Array<String> foundSerials;

	//for (int i = 0; i < TYPE_MAX; ++i)
	//{
	hid_device_info* deviceInfos = hid_enumerate(vid, 0); //force all PIDs since Streamdeck has changed them in the new products
	hid_device_info* dInfo = deviceInfos;


	while (dInfo != nullptr)
	{
		if (!isSupportedPID(dInfo->product_id))
		{
			String path(dInfo->path);
			if (!ignoredDevicePaths.contains(path))
			{
				ignoredDevicePaths.add(path);
				LOG("Ignoring Elgato device that isn't a supported Stream Deck : " << (dInfo->product_string != nullptr ? String(dInfo->product_string) : String("unknown")) << " (product id " << String::toHexString(dInfo->product_id) << ")");
			}
			dInfo = dInfo->next;
			continue;
		}

		StreamDeck* p = getItemWithSerial(String(dInfo->serial_number));


		if (p != nullptr)
		{
			//already opened, do nothing;
		}
		else
		{
			//open device
			openDevice(dInfo);
			changed = true;
		}

		foundSerials.add(dInfo->serial_number);
		dInfo = dInfo->next;
	}

	hid_free_enumeration(deviceInfos);


	Array<StreamDeck*> devicesToRemove;
	for (auto& d : devices)
	{
		if (d->transport != nullptr && d->transport->isNetwork()) continue; // opened and closed by their module
		if (!foundSerials.contains(d->serialNumber))
		{
			//if (d->flashState == Device::FLASHING) continue;
			LOG("Stream Deck removed : " << d->serialNumber);
			devicesToRemove.add(d);
		}
	}

	for (auto& d : devicesToRemove)
	{
		d->stopThread(2000); // the read thread calls the model's virtual methods, so stop it before deletion starts
		deviceManagerListeners.call(&StreamDeckManagerListener::deviceRemoved, d);
		devices.removeObject(d);
		changed = true;
	}

	if (changed)
	{
		queuedNotifier.addMessage(new StreamDeckManagerEvent(StreamDeckManagerEvent::DEVICES_CHANGED));
	}
}


StreamDeck* StreamDeckManager::getItemWithSerial(StringRef serial)
{
	for (auto& d : devices) if (d->serialNumber == serial) return d;
	return nullptr;
}

StreamDeck* StreamDeckManager::openDevice(hid_device_info* deviceInfo)
{
	if (deviceInfo->vendor_id == 0 || deviceInfo->product_id == 0 || deviceInfo->serial_number == 0) return nullptr;

	hid_device* d = hid_open(deviceInfo->vendor_id, deviceInfo->product_id, deviceInfo->serial_number);
	if (d == NULL)
	{
		DBG("Device could not be opened " << deviceInfo->serial_number);
		return nullptr;
	}

	LOG("Stream Deck added : " << deviceInfo->product_string << " (" << deviceInfo->manufacturer_string << ") " << deviceInfo->serial_number << " : " << String::toHexString(deviceInfo->vendor_id) << ", " << String::toHexString(deviceInfo->product_id) << ", " << deviceInfo->product_string);

	StreamDeck::Model model;
	switch (deviceInfo->product_id)
	{
	case PID_MINI: model = StreamDeck::MINI; break;
	case PID_V1: model = StreamDeck::STANDARD_V1; break;
	case PID_V2: case PID_MK2: model = StreamDeck::STANDARD_V2; break;
	case PID_XL: case PID_XL_V2: model = StreamDeck::XL; break;
	case PID_PLUS_XL: model = StreamDeck::PLUS_XL; break;
	case PID_PEDAL: model = StreamDeck::PEDAL; break;
	default:
		LOGERROR("StreamDeck model not supported : " << (int)deviceInfo->product_id);
		hid_close(d);
		return nullptr;
	}

	StreamDeck* cd = createDevice(model, new StreamDeckHidTransport(d), String(deviceInfo->serial_number));

	if (deviceInfo->product_string != nullptr) cd->productName = String(deviceInfo->product_string);
	devices.add(cd);
	deviceManagerListeners.call(&StreamDeckManagerListener::deviceAdded, cd);
	return cd;
}

StreamDeck* StreamDeckManager::createDevice(StreamDeck::Model model, StreamDeckTransport* transport, const String& serial)
{
	switch (model)
	{
	case StreamDeck::MINI: return new StreamDeckMini(transport, serial);
	case StreamDeck::STANDARD_V1: return new StreamDeckV1(transport, serial);
	case StreamDeck::STANDARD_V2: return new StreamDeckV2(transport, serial);
	case StreamDeck::XL: return new StreamDeckXL(transport, serial);
	case StreamDeck::PLUS_XL: return new StreamDeckPlusXL(transport, serial);
	case StreamDeck::PEDAL: return new StreamDeckPedal(transport, serial);
	}

	delete transport;
	return nullptr;
}

StreamDeck* StreamDeckManager::openNetworkDevice(const String& host, StreamDeck::Model model)
{
	StreamDeck* cd = createDevice(model, new StreamDeckDockTransport(host), getNetworkSerial(host));
	if (cd == nullptr) return nullptr;

	LOG("Stream Deck added on Network Dock " << host);
	cd->productName = "Network Dock " + host;
	devices.add(cd);
	deviceManagerListeners.call(&StreamDeckManagerListener::deviceAdded, cd);
	queuedNotifier.addMessage(new StreamDeckManagerEvent(StreamDeckManagerEvent::DEVICES_CHANGED));
	return cd;
}

void StreamDeckManager::closeNetworkDevice(StreamDeck* device)
{
	if (device == nullptr || !devices.contains(device)) return;

	device->stopThread(2000);
	deviceManagerListeners.call(&StreamDeckManagerListener::deviceRemoved, device);
	devices.removeObject(device);
	queuedNotifier.addMessage(new StreamDeckManagerEvent(StreamDeckManagerEvent::DEVICES_CHANGED));
}

bool StreamDeckManager::isSupportedPID(int pid)
{
	switch (pid)
	{
	case PID_MINI: case PID_V1: case PID_V2: case PID_MK2: case PID_XL: case PID_XL_V2: case PID_PLUS_XL: case PID_PEDAL:
		return true;
	}
	return false;
}

void StreamDeckManager::timerCallback()
{
	checkDevices();
}