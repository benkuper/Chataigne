/*
  ==============================================================================

    VSTChain.h
    Serializable audio effect chain used by timeline layers and clips.

  ==============================================================================
*/

#pragma once

class VSTChain :
	public ControllableContainer,
	public ChangeBroadcaster,
	public AudioPlayHead
{
public:
	VSTChain();
	~VSTChain() override;

	struct PluginInfo
	{
		String name;
		String error;
		bool enabled = true;
		bool hasEditor = false;
	};

	void prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock);
	void releaseResources();
	void processBlock(AudioBuffer<float>& buffer, MidiBuffer& midiMessages,
		const AudioPlayHead::CurrentPositionInfo* position = nullptr);
	void updatePosition(const AudioPlayHead::CurrentPositionInfo& position);
	Optional<AudioPlayHead::PositionInfo> getPosition() const override;

	void addPlugin(const PluginDescription& description);
	void removePlugin(int index);
	void movePlugin(int index, int direction);
	void setPluginEnabled(int index, bool enabled);
	Array<PluginInfo> getPluginInfos() const;
	AudioPluginInstance* getPlugin(int index) const;

	var getJSONData(bool includeNonOverriden = false) override;
	void loadJSONDataInternal(var data) override;
	InspectableEditor* getEditorInternal(bool isRoot, Array<Inspectable*> inspectables = Array<Inspectable*>()) override;

private:
	struct Slot
	{
		PluginDescription description;
		std::unique_ptr<AudioPluginInstance> instance;
		bool enabled = true;
		String loadError;
	};

	mutable CriticalSection pluginLock;
	OwnedArray<Slot> plugins;
	double currentSampleRate = 48000.0;
	int currentBlockSize = 512;
	AudioPlayHead::CurrentPositionInfo positionInfo;

	std::unique_ptr<AudioPluginInstance> createInstance(const PluginDescription& description, String& error);
	void notifyChanged();

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VSTChain)
};

class VSTChainEditor;

class VSTPluginEditorWindow :
	public DocumentWindow
{
public:
	VSTPluginEditorWindow(VSTChainEditor* owner, AudioPluginInstance* plugin);
	~VSTPluginEditorWindow() override;

	void closeButtonPressed() override;
	AudioPluginInstance* plugin;

private:
	Component::SafePointer<VSTChainEditor> owner;
};

class VSTChainEditor :
	public Component,
	public ChangeListener,
	public Button::Listener
{
public:
	VSTChainEditor(VSTChain* chain);
	~VSTChainEditor() override;

	void resized() override;
	void changeListenerCallback(ChangeBroadcaster* source) override;
	void buttonClicked(Button* button) override;
	void showAddMenu();
	void showParameters(int index);
	void closePluginWindow(VSTPluginEditorWindow* window);
	void updateContentHeight();

private:
	struct Row
	{
		TextButton enabled;
		TextButton name;
		TextButton moveUp{ "<" };
		TextButton moveDown{ ">" };
		TextButton remove{ "x" };
	};

	WeakReference<ControllableContainer> chain;
	VSTChain* getChain() const { return static_cast<VSTChain*>(chain.get()); }
	TextButton addButton{ "Add VST" };
	OwnedArray<Row> rows;
	OwnedArray<VSTPluginEditorWindow> pluginWindows;
};
