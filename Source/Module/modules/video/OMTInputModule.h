/*
  ==============================================================================

    OMTInputModule.h

  ==============================================================================
*/

#pragma once

#include "VideoInputModule.h"
#include "VideoNetworkRuntime.h"
#include <condition_variable>
#include <mutex>

class OMTInputModule :
	public VideoInputModule,
	private juce::Thread
{
public:
	OMTInputModule();
	~OMTInputModule() override;

	static Module* create() { return new OMTInputModule(); }
	String getTypeString() const override { return "OMT in"; }

	juce::StringArray getAvailableSources() const override;
	void refreshSources() override;

	void onContainerParameterChangedInternal(Parameter* p) override;
	void onContainerTriggerTriggered(Trigger* t) override;
	void handleAsyncUpdate() override;
	void clearItem() override;

private:
	void run() override;
	void stopWorker();
	void updateConfigFromParams();

	juce::StringArray sourcesSnapshot;
	mutable juce::CriticalSection discoveryLock;

	std::mutex stateLock;
	std::condition_variable stateSignal;
	bool configDirty = true;
	bool configEnabled = false;
	String configSource;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(OMTInputModule)
};
