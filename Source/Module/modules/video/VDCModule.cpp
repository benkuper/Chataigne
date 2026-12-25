/*
  ==============================================================================

    VDCModule.cpp

  ==============================================================================
*/

#include "VDCModule.h"

using namespace juce;

VDCModule::VDCModule() :
	VideoInputModule("Video Device")
{
	refreshSources();
	startTimerHz(1);
}

VDCModule::~VDCModule()
{
	stopTimer();
	clearItem();
}

StringArray VDCModule::getAvailableSources() const
{
	const ScopedLock sl(devicesLock);
	return availableSnapshot;
}

void VDCModule::refreshSources()
{
	rescanRequested = true;
	startTimer(250);
}

void VDCModule::onContainerTriggerTriggered(Trigger* t)
{
	if (t == refreshTrigger) refreshSources();
}

void VDCModule::onContainerParameterChangedInternal(Parameter* p)
{
	VideoInputModule::onContainerParameterChangedInternal(p);
	if (p == selectedSource || p == enabled)
	{
		startTimer(50);
		rescanRequested = false;
	}
}

void VDCModule::handleAsyncUpdate()
{
	VideoInputModule::handleAsyncUpdate();

	updateSourceOptions(getAvailableSources());
}

void VDCModule::timerCallback()
{
	const bool wantsDevice = enabled->boolValue() && selectedSource->getValueData().toString().isNotEmpty();

	if (rescanRequested)
	{
		rescanRequested = false;
		devices = CameraDevice::getAvailableDevices();
		{
			const ScopedLock sl(devicesLock);
			availableSnapshot = devices;
		}
		triggerAsyncUpdate();
	}

	openSelectedDevice();

	// DirectShow often fails the very first open of a camera. Keep a retry
	// timer while a wanted device is not open yet, instead of leaving the
	// module in a dead "could not open" state until a manual toggle.
	if (wantsDevice && camera == nullptr) startTimer(1000);
}

void VDCModule::openSelectedDevice()
{
	const String wanted = enabled->boolValue() ? selectedSource->getValueData().toString() : String();
	if (camera != nullptr && wanted == openedDeviceName) return;

	if (camera != nullptr)
	{
		camera->removeListener(this);
		camera.reset();
		openedDeviceName.clear();
		reportStatus(wanted.isEmpty() ? "No device selected" : "Disconnected", false);
	}

	if (wanted.isEmpty())
	{
		reportStatus("No device selected", false);
		return;
	}

	if (devices.isEmpty()) devices = CameraDevice::getAvailableDevices();
	const int index = devices.indexOf(wanted);
	if (index < 0)
	{
		reportReceiverError("Device not found: " + wanted);
		return;
	}

	reportStatus("Opening " + wanted + "...", false);
	camera.reset(CameraDevice::openDevice(index, 320, 180, 1920, 1080, true));
	if (camera == nullptr)
	{
		reportReceiverError("Could not open " + wanted);
		return;
	}

	camera->onErrorOccurred = [this](const String& err) { reportReceiverError(err); };
	fpsWindowStartMs = Time::getMillisecondCounterHiRes();
	fpsFrameCount = 0;
	cameraFps = 30.0f;
	camera->addListener(this);
	openedDeviceName = wanted;
}

void VDCModule::imageReceived(const Image& image)
{
	if (cleared.load() || !image.isValid()) return;

	fpsFrameCount++;
	const double now = Time::getMillisecondCounterHiRes();
	if (now - fpsWindowStartMs >= 1000.0)
	{
		cameraFps = (float) (fpsFrameCount * 1000.0 / (now - fpsWindowStartMs));
		fpsFrameCount = 0;
		fpsWindowStartMs = now;
	}

	{
		Image::BitmapData data(image, Image::BitmapData::readOnly);
		if (data.pixelFormat == Image::ARGB)
		{
			pushFrame((const uint8*) data.getLinePointer(0), image.getWidth(), image.getHeight(), data.lineStride, cameraFps);
			return;
		}
	}

	if (argbScratch.getWidth() != image.getWidth() || argbScratch.getHeight() != image.getHeight())
		argbScratch = Image(Image::ARGB, image.getWidth(), image.getHeight(), true);
	{
		Graphics g(argbScratch);
		g.drawImageAt(image, 0, 0);
	}

	Image::BitmapData data(argbScratch, Image::BitmapData::readOnly);
	pushFrame((const uint8*) data.getLinePointer(0), argbScratch.getWidth(), argbScratch.getHeight(), data.lineStride, cameraFps);
}

void VDCModule::clearItem()
{
	stopTimer();
	if (camera != nullptr)
	{
		camera->removeListener(this);
		camera.reset();
	}
	openedDeviceName.clear();
	VideoInputModule::clearItem();
}
