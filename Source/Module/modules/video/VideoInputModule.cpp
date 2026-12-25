/*
  ==============================================================================

    VideoInputModule.cpp

  ==============================================================================
*/

#include "VideoInputModule.h"

using namespace juce;

VideoInputModule::VideoInputModule(const String& typeName) :
	Module(typeName)
{
	setupIOConfiguration(false, true);
	hideScripts();

	selectedSource = moduleParams.addEnumParameter("Source", "Input signal / device to receive. Refresh to rescan.");
	refreshTrigger = moduleParams.addTrigger("Refresh", "Rescan for new sources/devices");
	status = moduleParams.addStringParameter("Status", "Receiver status", "Disconnected");
	status->setControllableFeedbackOnly(true);
	status->isSavable = false;

	connected = moduleParams.addBoolParameter("Connected", "True while frames are arriving", false);
	connected->setControllableFeedbackOnly(true);
	connected->isSavable = false;

	videoWidth = moduleParams.addIntParameter("Width", "Incoming video width", 0);
	videoHeight = moduleParams.addIntParameter("Height", "Incoming video height", 0);
	measuredFps = moduleParams.addFloatParameter("FPS", "Incoming frame rate", 0.0f);

	for (Parameter* p : { (Parameter*) videoWidth, (Parameter*) videoHeight, (Parameter*) measuredFps })
	{
		p->setControllableFeedbackOnly(true);
		p->isSavable = false;
	}
}

VideoInputModule::~VideoInputModule()
{
	cleared.store(true);
	cancelPendingUpdate();
}

void VideoInputModule::updateSourceOptions(const StringArray& names)
{
	if (selectedSource == nullptr) return;

	if (names == lastBuiltSources && !selectedSource->getValueData().isVoid()) return;
	lastBuiltSources = names;

	const String previous = selectedSource->getValueData().toString();

	// Do NOT clearOptions(): that resets the stored key to "" and loses the user's
	// manual selection on every discovery refresh. Only add newly visible sources.
	for (const auto& n : names)
		if (n.isNotEmpty()) selectedSource->addOption(n, n, false);

	// Auto-select the first source only when nothing is selected yet.
	if (previous.isEmpty() && !names.isEmpty())
		selectedSource->setValueWithData(names[0]);
}

void VideoInputModule::clearItem()
{
	cleared.store(true);
	cancelPendingUpdate();
	Module::clearItem();
}

void VideoInputModule::pushFrame(const uint8* bgra, int w, int h, int rowBytes, float fps)
{
	if (cleared.load() || bgra == nullptr || w <= 0 || h <= 0) return;
	if (rowBytes < w * 4) return;

	{
		const ScopedLock sl(frameLock);
		const size_t needed = (size_t) w * (size_t) h * 4;
		if (frameBuffer.getSize() < needed)
			frameBuffer.setSize(needed, true);

		const size_t rowCopy = (size_t) w * 4;
		uint8* dst = (uint8*) frameBuffer.getData();
		for (int y = 0; y < h; ++y)
			memcpy(dst + (size_t) y * rowCopy, bgra + (size_t) y * (size_t) rowBytes, rowCopy);

		frameW = w;
		frameH = h;
		frameRowBytes = (int) rowCopy;
		frameFps = fps;
		lastFrameMs = Time::getMillisecondCounterHiRes();
		++frameVersion;
	}

	reportStatus("Receiving", true);
}

void VideoInputModule::reportReceiverError(const String& message)
{
	reportStatus(message, false);
}

void VideoInputModule::reportStatus(const String& message, bool isConnected)
{
	if (cleared.load()) return;
	{
		const ScopedLock sl(statusLock);
		if (pendingStatus == message && statusConnected.load() == isConnected && statusDirty.load())
			return;
		pendingStatus = message;
	}
	statusConnected.store(isConnected);
	statusDirty.store(true);
	triggerAsyncUpdate();
}

bool VideoInputModule::copyLatestFrame(MemoryBlock& dest, int& w, int& h, int& rowBytes, float& fps, uint64_t& outVersion) const
{
	const ScopedLock sl(frameLock);
	if (frameBuffer.getData() == nullptr || frameW <= 0 || frameH <= 0) return false;

	const size_t bytes = (size_t) frameRowBytes * (size_t) frameH;
	if (dest.getSize() < bytes)
		dest.setSize(bytes, false);
	memcpy(dest.getData(), frameBuffer.getData(), bytes);

	w = frameW;
	h = frameH;
	rowBytes = frameRowBytes;
	fps = frameFps;
	outVersion = frameVersion;
	return true;
}

Image VideoInputModule::getLatestImage()
{
	const ScopedLock sl(frameLock);
	if (frameBuffer.getData() == nullptr || frameW <= 0 || frameH <= 0) return {};

		Image img(Image::PixelFormat::ARGB, frameW, frameH, true);
	Image::BitmapData data(img, Image::BitmapData::writeOnly);
	const uint8* src = (const uint8*) frameBuffer.getData();
	for (int y = 0; y < frameH; ++y)
		memcpy(data.getLinePointer(y), src + (size_t) y * (size_t) frameRowBytes,
			(size_t) frameW * sizeof(PixelARGB));
	return img;
}

uint64_t VideoInputModule::getFrameVersion() const
{
	const ScopedLock sl(frameLock);
	return frameVersion;
}

void VideoInputModule::handleAsyncUpdate()
{
	if (cleared.load()) return;

	const ScopedLock sl(frameLock);
	if (frameVersion > 0)
	{
		videoWidth->setValue(frameW);
		videoHeight->setValue(frameH);
		measuredFps->setValue(frameFps);
	}

	if (statusDirty.load())
	{
		const ScopedLock sl(statusLock);
		connected->setValue(statusConnected.load());
		status->setValue(pendingStatus);
		statusDirty.store(false);
	}
}
