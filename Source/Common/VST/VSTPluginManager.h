/*
  ==============================================================================

    VSTPluginManager.h
    VST discovery and global scan-folder preferences.

  ==============================================================================
*/

#pragma once

class VSTPluginManager :
	public Thread,
	public AsyncUpdater,
	public ChangeBroadcaster
{
public:
	juce_DeclareSingleton(VSTPluginManager, true);

	VSTPluginManager();
	~VSTPluginManager() override;

	AudioPluginFormatManager formats;
	KnownPluginList knownPlugins;

	StringArray getFolders() const;
	void setFolders(const StringArray& folders);
	void addFolder(const File& folder);
	void removeFolder(int index);
	void startScan();
	bool isScanning() const { return isThreadRunning(); }
	File getPluginListFile() const;

	void run() override;
	void handleAsyncUpdate() override;

private:
	File getDeadMansPedalFile() const;
	void savePluginList();
	void loadPluginList();

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(VSTPluginManager)
};

class VSTSettingsEditor :
	public Component,
	public Button::Listener,
	public ChangeListener
{
public:
	VSTSettingsEditor();
	~VSTSettingsEditor() override;

	void resized() override;
	void buttonClicked(Button* button) override;
	void changeListenerCallback(ChangeBroadcaster* source) override;
	void rebuild();
	void updateContentHeight();

private:
	TextButton addButton{ "Add folder" };
	TextButton rescanButton{ "Rescan" };
	Label statusLabel;
	struct FolderRow
	{
		Label path;
		TextButton remove{ "x" };
	};
	OwnedArray<FolderRow> rows;
};
