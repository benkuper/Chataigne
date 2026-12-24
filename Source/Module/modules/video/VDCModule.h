/*
  ==============================================================================

    VDCModule.h (Video Device Class)

    Local video capture module (webcams / USB-HDMI capture cards) using
    juce::CameraDevice. Devices are discovered through
    CameraDevice::getAvailableDevices().

  ==============================================================================
*/

#pragma once

#include "VideoInputModule.h"

class VDCModule :
	public VideoInputModule,
	public juce::CameraDevice::Listener,
	private juce::Timer
{
public:
	VDCModule();
	~VDCModule() override;

	static Module* create() { return new VDCModule(); }
	String getTypeString() const override { return "Video Device"; }

	juce::StringArray getAvailableSources() const override;
	void refreshSources() override;

	void imageReceived(const juce::Image& image) override;
	void onContainerParameterChangedInternal(Parameter* p) override;
	void onContainerTriggerTriggered(Trigger* t) override;
	void handleAsyncUpdate() override;
	void clearItem() override;

private:
	void timerCallback() override;
	void openSelectedDevice();

	juce::StringArray devices;
	juce::StringArray availableSnapshot;
	mutable juce::CriticalSection devicesLock;
	std::unique_ptr<juce::CameraDevice> camera;
	String openedDeviceName;
	bool rescanRequested = true;

	double fpsWindowStartMs = 0.0;
	int fpsFrameCount = 0;
	float cameraFps = 30.0f;
	juce::Image argbScratch;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VDCModule)
};
