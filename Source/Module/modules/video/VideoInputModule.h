/*
  ==============================================================================

    VideoInputModule.h

    Shared base for live video input modules (NDI in, OMT in, VDC).

    Receivers push top-down BGRA frames from their worker / capture thread via
    pushFrame(). The latest frame is kept in memory for the Video Preview
    panel (when the module is selected) and for VideoPlayerEngine-backed
    clips on a VideoLayer timeline.

  ==============================================================================
*/

#pragma once

#include "../../Module.h"
#include <atomic>
#include <cstdint>

class VideoInputModule :
	public Module,
	protected juce::AsyncUpdater
{
public:
	VideoInputModule(const String& typeName);
	~VideoInputModule() override;

	// Selection & runtime feedback
	EnumParameter* selectedSource = nullptr;
	Trigger* refreshTrigger = nullptr;
	StringParameter* status = nullptr;
	BoolParameter* connected = nullptr;
	IntParameter* videoWidth = nullptr;
	IntParameter* videoHeight = nullptr;
	FloatParameter* measuredFps = nullptr;

	// Discovery : list of source / device names currently visible
	virtual juce::StringArray getAvailableSources() const = 0;
	virtual void refreshSources() = 0;

	// Rebuild the Source dropdown options on the message thread, preserving the
	// current selection when it is still present (or auto-selecting the first).
	void updateSourceOptions(const juce::StringArray& names);

	// Worker-thread entry point. Pixels are top-down BGRA (4 bytes per pixel).
	void pushFrame(const juce::uint8* bgra, int w, int h, int rowBytes, float fps);
	void reportReceiverError(const String& message);

	// Thread-safe snapshot of the latest frame (rowBytes may differ from w*4).
	bool copyLatestFrame(juce::MemoryBlock& dest, int& w, int& h, int& rowBytes, float& fps, uint64_t& outVersion) const;
	juce::Image getLatestImage();
	uint64_t getFrameVersion() const;

	void handleAsyncUpdate() override;
	void clearItem() override;

protected:
	void reportStatus(const String& message, bool isConnected);

	mutable juce::CriticalSection frameLock;
	juce::MemoryBlock frameBuffer;
	int frameW = 0;
	int frameH = 0;
	int frameRowBytes = 0;
	float frameFps = 0.0f;
	uint64_t frameVersion = 0;
	double lastFrameMs = 0.0;

	std::atomic<bool> cleared { false };
	mutable juce::CriticalSection statusLock;
	String pendingStatus;
	std::atomic<bool> statusDirty { false };
	std::atomic<bool> statusConnected { false };

	juce::StringArray lastBuiltSources;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VideoInputModule)
};
