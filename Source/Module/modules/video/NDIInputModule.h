/*
  ==============================================================================

    NDIInputModule.h

  ==============================================================================
*/

#pragma once

#include "VideoInputModule.h"
#include "VideoNetworkRuntime.h"
#include <condition_variable>
#include <mutex>

class NDIInputModule :
	public VideoInputModule,
	private juce::Thread
{
public:
	NDIInputModule();
	~NDIInputModule() override;

	static Module* create() { return new NDIInputModule(); }
	String getTypeString() const override { return "NDI in"; }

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

	// Deep copies of the connected NDI source strings, kept alive while the
	// receiver exists so NDI never dereferences its own (replaced) sources array.
	String sourceNameCopy, sourceUrlCopy;

	std::mutex stateLock;
	std::condition_variable stateSignal;
	bool configDirty = true;
	bool configEnabled = false;
	String configSource;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(NDIInputModule)
};
