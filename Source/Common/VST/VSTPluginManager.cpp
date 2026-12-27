/*
  ==============================================================================

    VSTPluginManager.cpp

  ==============================================================================
*/

#include "JuceHeader.h"
#include "VSTPluginManager.h"

juce_ImplementSingleton(VSTPluginManager)

VSTPluginManager::VSTPluginManager() :
	Thread("VST Plugin Scanner")
{
	formats.addDefaultFormats();
	loadPluginList();
}

VSTPluginManager::~VSTPluginManager()
{
	stopThread(10000);
	cancelPendingUpdate();
}

StringArray VSTPluginManager::getFolders() const
{
	StringArray result;
	if (GlobalSettings::getInstanceWithoutCreating() == nullptr) return result;
	const String encoded = GlobalSettings::getInstance()->vstFoldersData->stringValue();
	const var data = JSON::parse(encoded);
	if (auto* folders = data.getArray())
		for (const auto& folder : *folders) result.add(folder.toString());
	return result;
}

void VSTPluginManager::setFolders(const StringArray& folders)
{
	if (GlobalSettings::getInstanceWithoutCreating() == nullptr) return;
	Array<var> values;
	for (const auto& folder : folders) values.add(folder);
	GlobalSettings::getInstance()->vstFoldersData->setValue(JSON::toString(var(values)));
	sendChangeMessage();
}

void VSTPluginManager::addFolder(const File& folder)
{
	if (!folder.isDirectory()) return;
	auto folders = getFolders();
	folders.addIfNotAlreadyThere(folder.getFullPathName());
	setFolders(folders);
}

void VSTPluginManager::removeFolder(int index)
{
	auto folders = getFolders();
	if (!isPositiveAndBelow(index, folders.size())) return;
	folders.remove(index);
	setFolders(folders);
}

File VSTPluginManager::getPluginListFile() const
{
	return File::getSpecialLocation(File::userApplicationDataDirectory)
		.getChildFile("Chataigne").getChildFile("VSTPlugins.xml");
}

File VSTPluginManager::getDeadMansPedalFile() const
{
	return File::getSpecialLocation(File::userApplicationDataDirectory)
		.getChildFile("Chataigne").getChildFile("VSTScanCrashes.txt");
}

void VSTPluginManager::loadPluginList()
{
	const auto file = getPluginListFile();
	if (!file.existsAsFile()) return;
	if (auto xml = XmlDocument::parse(file)) knownPlugins.recreateFromXml(*xml);
}

void VSTPluginManager::savePluginList()
{
	if (auto xml = knownPlugins.createXml())
	{
		getPluginListFile().getParentDirectory().createDirectory();
		xml->writeTo(getPluginListFile());
	}
}

void VSTPluginManager::startScan()
{
	if (isThreadRunning()) return;
	if (GlobalSettings::getInstanceWithoutCreating() != nullptr)
		GlobalSettings::getInstance()->vstScanStatus->setValue("Scanning VST folders...");
	startThread();
	triggerAsyncUpdate();
}

void VSTPluginManager::run()
{
	PluginDirectoryScanner::applyBlacklistingsFromDeadMansPedal(knownPlugins, getDeadMansPedalFile());
	FileSearchPath searchPaths;
	for (const auto& folder : getFolders()) searchPaths.add(File(folder));

	for (auto* format : formats.getFormats())
	{
		if (threadShouldExit()) break;
		if (!format->canScanForPlugins()) continue;
		PluginDirectoryScanner scanner(knownPlugins, *format, searchPaths, true, getDeadMansPedalFile());
		String pluginName;
		while (!threadShouldExit() && scanner.scanNextFile(true, pluginName)) {}
	}
	knownPlugins.sort(KnownPluginList::sortAlphabetically, true);
	knownPlugins.scanFinished();
	triggerAsyncUpdate();
}

void VSTPluginManager::handleAsyncUpdate()
{
	savePluginList();
	if (GlobalSettings::getInstanceWithoutCreating() != nullptr)
	{
		const String status = isScanning() ? "Scanning VST folders..."
			: String(knownPlugins.getNumTypes()) + " plugins found";
		GlobalSettings::getInstance()->vstScanStatus->setValue(status);
	}
	sendChangeMessage();
}

VSTSettingsEditor::VSTSettingsEditor()
{
	addAndMakeVisible(addButton);
	addAndMakeVisible(rescanButton);
	addAndMakeVisible(statusLabel);
	addButton.addListener(this);
	rescanButton.addListener(this);
	VSTPluginManager::getInstance()->addChangeListener(this);
	rebuild();
}

VSTSettingsEditor::~VSTSettingsEditor()
{
	if (VSTPluginManager::getInstanceWithoutCreating() != nullptr)
		VSTPluginManager::getInstance()->removeChangeListener(this);
}

void VSTSettingsEditor::rebuild()
{
	rows.clear();
	for (const auto& folder : VSTPluginManager::getInstance()->getFolders())
	{
		auto* row = new FolderRow();
		row->path.setText(folder, dontSendNotification);
		row->path.setMinimumHorizontalScale(0.4f);
		addAndMakeVisible(row->path);
		addAndMakeVisible(row->remove);
		row->remove.addListener(this);
		rows.add(row);
	}
	statusLabel.setText(GlobalSettings::getInstance()->vstScanStatus->stringValue(), dontSendNotification);
	rescanButton.setEnabled(!VSTPluginManager::getInstance()->isScanning());
	updateContentHeight();
}

void VSTSettingsEditor::changeListenerCallback(ChangeBroadcaster*)
{
	rebuild();
}

void VSTSettingsEditor::buttonClicked(Button* button)
{
	if (button == &addButton)
	{
		auto* chooser = new FileChooser("Add VST folder", File(), "*");
		chooser->launchAsync(FileBrowserComponent::openMode | FileBrowserComponent::canSelectDirectories,
			[safeThis = Component::SafePointer<VSTSettingsEditor>(this)](const FileChooser& fc)
			{
				if (safeThis == nullptr || fc.getResults().isEmpty()) return;
				VSTPluginManager::getInstance()->addFolder(fc.getResult());
			});
		return;
	}
	if (button == &rescanButton)
	{
		VSTPluginManager::getInstance()->startScan();
		return;
	}
	for (int i = 0; i < rows.size(); ++i)
		if (button == &rows[i]->remove)
		{
			VSTPluginManager::getInstance()->removeFolder(i);
			return;
		}
}

void VSTSettingsEditor::updateContentHeight()
{
	setSize(getWidth(), 62 + rows.size() * 28);
}

void VSTSettingsEditor::resized()
{
	auto r = getLocalBounds();
	auto buttons = r.removeFromTop(28);
	rescanButton.setBounds(buttons.removeFromRight(90));
	addButton.setBounds(buttons);
	statusLabel.setBounds(r.removeFromTop(28));
	for (auto* row : rows)
	{
		auto line = r.removeFromTop(28);
		row->remove.setBounds(line.removeFromRight(28));
		row->path.setBounds(line);
	}
}
