/*
  ==============================================================================

    VSTChain.cpp

  ==============================================================================
*/

#include "JuceHeader.h"
#include "VSTChain.h"
#include "VSTPluginManager.h"

VSTChain::VSTChain() :
	ControllableContainer("VST Effects")
{
	editorIsCollapsed = true;
}

VSTChain::~VSTChain()
{
	sendChangeMessage();
	releaseResources();
}

std::unique_ptr<AudioPluginInstance> VSTChain::createInstance(const PluginDescription& description, String& error)
{
	if (VSTPluginManager::getInstanceWithoutCreating() == nullptr) return nullptr;
	return VSTPluginManager::getInstance()->formats.createPluginInstance(description, currentSampleRate, currentBlockSize, error);
}

void VSTChain::prepareToPlay(double sampleRate, int maximumExpectedSamplesPerBlock)
{
	const ScopedLock lock(pluginLock);
	currentSampleRate = sampleRate > 0 ? sampleRate : 48000.0;
	currentBlockSize = jmax(1, maximumExpectedSamplesPerBlock);
	for (auto* slot : plugins)
	{
		if (slot->instance == nullptr) continue;
		slot->instance->setPlayConfigDetails(0, slot->instance->getTotalNumOutputChannels(), currentSampleRate, currentBlockSize);
		slot->instance->prepareToPlay(currentSampleRate, currentBlockSize);
	}
}

void VSTChain::releaseResources()
{
	const ScopedLock lock(pluginLock);
	for (auto* slot : plugins)
		if (slot->instance != nullptr) slot->instance->releaseResources();
}

void VSTChain::processBlock(AudioBuffer<float>& buffer, MidiBuffer& midiMessages,
	const AudioPlayHead::CurrentPositionInfo* position)
{
	const ScopedLock lock(pluginLock);
	if (position != nullptr) positionInfo = *position;
	for (auto* slot : plugins)
		if (slot->enabled && slot->instance != nullptr)
			slot->instance->processBlock(buffer, midiMessages);
}

void VSTChain::updatePosition(const AudioPlayHead::CurrentPositionInfo& position)
{
	const ScopedLock lock(pluginLock);
	positionInfo = position;
}

Optional<AudioPlayHead::PositionInfo> VSTChain::getPosition() const
{
	const ScopedLock lock(pluginLock);
	AudioPlayHead::PositionInfo result;
	result.setTimeInSamples(positionInfo.timeInSamples);
	result.setTimeInSeconds(positionInfo.timeInSeconds);
	result.setBpm(positionInfo.bpm);
	result.setTimeSignature(AudioPlayHead::TimeSignature{ positionInfo.timeSigNumerator, positionInfo.timeSigDenominator });
	result.setPpqPosition(positionInfo.ppqPosition);
	result.setPpqPositionOfLastBarStart(positionInfo.ppqPositionOfLastBarStart);
	result.setFrameRate(positionInfo.frameRate);
	result.setEditOriginTime(positionInfo.editOriginTime);
	result.setLoopPoints(AudioPlayHead::LoopPoints{ positionInfo.ppqLoopStart, positionInfo.ppqLoopEnd });
	result.setIsPlaying(positionInfo.isPlaying);
	result.setIsRecording(positionInfo.isRecording);
	result.setIsLooping(positionInfo.isLooping);
	return result;
}

void VSTChain::addPlugin(const PluginDescription& description)
{
	String error;
	auto instance = createInstance(description, error);
	{
		const ScopedLock lock(pluginLock);
		auto* slot = new Slot();
		slot->description = description;
		slot->loadError = error;
		if (instance != nullptr)
		{
			instance->enableAllBuses();
			instance->setPlayHead(this);
			instance->setPlayConfigDetails(0, instance->getTotalNumOutputChannels(), currentSampleRate, currentBlockSize);
			instance->prepareToPlay(currentSampleRate, currentBlockSize);
			slot->instance = std::move(instance);
		}
		plugins.add(slot);
	}
	if (error.isNotEmpty()) LOGERROR("Could not load VST plugin " + description.name + " : " + error);
	notifyChanged();
}

void VSTChain::removePlugin(int index)
{
	sendChangeMessage();
	{
		const ScopedLock lock(pluginLock);
		if (!isPositiveAndBelow(index, plugins.size())) return;
		plugins.remove(index);
	}
	notifyChanged();
}

void VSTChain::movePlugin(int index, int direction)
{
	{
		const ScopedLock lock(pluginLock);
		const int newIndex = index + direction;
		if (!isPositiveAndBelow(index, plugins.size()) || !isPositiveAndBelow(newIndex, plugins.size())) return;
		plugins.move(index, newIndex);
	}
	notifyChanged();
}

void VSTChain::setPluginEnabled(int index, bool enabled)
{
	{
		const ScopedLock lock(pluginLock);
		if (!isPositiveAndBelow(index, plugins.size())) return;
		plugins[index]->enabled = enabled;
	}
	notifyChanged();
}

Array<VSTChain::PluginInfo> VSTChain::getPluginInfos() const
{
	const ScopedLock lock(pluginLock);
	Array<PluginInfo> result;
	for (auto* slot : plugins)
	{
		PluginInfo info;
		info.name = slot->description.name;
		info.error = slot->loadError;
		info.enabled = slot->enabled;
		info.hasEditor = slot->instance != nullptr;
		result.add(info);
	}
	return result;
}

AudioPluginInstance* VSTChain::getPlugin(int index) const
{
	const ScopedLock lock(pluginLock);
	return isPositiveAndBelow(index, plugins.size()) ? plugins[index]->instance.get() : nullptr;
}

var VSTChain::getJSONData(bool includeNonOverriden)
{
	var data = ControllableContainer::getJSONData(includeNonOverriden);
	Array<var> pluginData;
	const ScopedLock lock(pluginLock);
	for (auto* slot : plugins)
	{
		var item(new DynamicObject());
		auto* object = item.getDynamicObject();
		const auto& d = slot->description;
		object->setProperty("name", d.name);
		object->setProperty("descriptiveName", d.descriptiveName);
		object->setProperty("pluginFormatName", d.pluginFormatName);
		object->setProperty("category", d.category);
		object->setProperty("manufacturerName", d.manufacturerName);
		object->setProperty("version", d.version);
		object->setProperty("fileOrIdentifier", d.fileOrIdentifier);
		object->setProperty("lastFileModTime", d.lastFileModTime.toMilliseconds());
		object->setProperty("lastInfoUpdateTime", d.lastInfoUpdateTime.toMilliseconds());
		object->setProperty("uniqueId", d.uniqueId);
		object->setProperty("isInstrument", d.isInstrument);
		object->setProperty("numInputChannels", d.numInputChannels);
		object->setProperty("numOutputChannels", d.numOutputChannels);
		object->setProperty("enabled", slot->enabled);
		if (slot->instance != nullptr)
		{
			MemoryBlock state;
			slot->instance->getStateInformation(state);
			object->setProperty("state", state.toBase64Encoding());
		}
		pluginData.add(item);
	}
	data.getDynamicObject()->setProperty("plugins", pluginData);
	return data;
}

void VSTChain::loadJSONDataInternal(var data)
{
	sendChangeMessage();
	{
		const ScopedLock lock(pluginLock);
		plugins.clear();
	}
	ControllableContainer::loadJSONDataInternal(data);
	if (auto* savedPlugins = data.getProperty("plugins", var()).getArray())
	{
		for (const auto& item : *savedPlugins)
		{
			PluginDescription d;
			d.name = item.getProperty("name", "").toString();
			d.descriptiveName = item.getProperty("descriptiveName", d.name).toString();
			d.pluginFormatName = item.getProperty("pluginFormatName", "").toString();
			d.category = item.getProperty("category", "").toString();
			d.manufacturerName = item.getProperty("manufacturerName", "").toString();
			d.version = item.getProperty("version", "").toString();
			d.fileOrIdentifier = item.getProperty("fileOrIdentifier", "").toString();
			d.lastFileModTime = Time((int64) item.getProperty("lastFileModTime", 0));
			d.lastInfoUpdateTime = Time((int64) item.getProperty("lastInfoUpdateTime", 0));
			d.uniqueId = item.getProperty("uniqueId", 0);
			d.isInstrument = item.getProperty("isInstrument", false);
			d.numInputChannels = item.getProperty("numInputChannels", 0);
			d.numOutputChannels = item.getProperty("numOutputChannels", 2);
			addPlugin(d);
			if (plugins.isEmpty()) continue;
			auto* slot = plugins.getLast();
			slot->enabled = item.getProperty("enabled", true);
			MemoryBlock state;
			if (state.fromBase64Encoding(item.getProperty("state", "").toString()) && slot->instance != nullptr)
				slot->instance->setStateInformation(state.getData(), (int) state.getSize());
		}
	}
	notifyChanged();
}

InspectableEditor* VSTChain::getEditorInternal(bool isRoot, Array<Inspectable*>)
{
	return new GenericComponentEditor(this, new VSTChainEditor(this), isRoot);
}

void VSTChain::notifyChanged()
{
	sendChangeMessage();
	if (!isCurrentlyLoadingData && Engine::mainEngine != nullptr) Engine::mainEngine->setChangedFlag(true);
}

VSTChainEditor::VSTChainEditor(VSTChain* c) :
	chain(c)
{
	addAndMakeVisible(addButton);
	addButton.addListener(this);
	getChain()->addChangeListener(this);
	changeListenerCallback(getChain());
}

VSTChainEditor::~VSTChainEditor()
{
	pluginWindows.clear();
	if (!chain.wasObjectDeleted()) getChain()->removeChangeListener(this);
}

void VSTChainEditor::changeListenerCallback(ChangeBroadcaster*)
{
	pluginWindows.clear();
	rows.clear();
	if (chain.wasObjectDeleted()) return;
	for (const auto& info : getChain()->getPluginInfos())
	{
		auto* row = new Row();
		row->enabled.setButtonText(info.enabled ? "On" : "Off");
		row->enabled.setColour(TextButton::buttonColourId, info.enabled ? Colours::darkgreen : Colours::darkgrey);
		row->enabled.setTooltip(info.error);
		row->name.setButtonText(info.name + (info.error.isNotEmpty() ? " (load failed)" : ""));
		row->name.setEnabled(info.hasEditor);
		for (auto* button : { &row->enabled, &row->name, &row->moveUp, &row->moveDown, &row->remove })
		{
			addAndMakeVisible(button);
			button->addListener(this);
		}
		rows.add(row);
	}
	updateContentHeight();
}

void VSTChainEditor::showAddMenu()
{
	if (chain.wasObjectDeleted() || VSTPluginManager::getInstanceWithoutCreating() == nullptr) return;
	auto types = VSTPluginManager::getInstance()->knownPlugins.getTypes();
	if (types.isEmpty())
	{
		AlertWindow::showMessageBoxAsync(AlertWindow::InfoIcon, "No VST plugins", "Add plugin folders in Global Settings > VST Plugins, then click Rescan.");
		return;
	}
	PopupMenu menu;
	KnownPluginList::addToMenu(menu, types, KnownPluginList::sortAlphabetically);
	menu.showMenuAsync(PopupMenu::Options(), [safeThis = Component::SafePointer<VSTChainEditor>(this), types](int result)
		{
			if (safeThis == nullptr || result == 0 || safeThis->chain.wasObjectDeleted()) return;
			const int index = KnownPluginList::getIndexChosenByMenu(types, result);
			if (isPositiveAndBelow(index, types.size())) safeThis->getChain()->addPlugin(types.getReference(index));
		});
}

void VSTChainEditor::showParameters(int index)
{
	if (chain.wasObjectDeleted()) return;
	if (auto* plugin = getChain()->getPlugin(index))
	{
		for (auto* window : pluginWindows)
			if (window->plugin == plugin)
			{
				window->toFront(true);
				return;
			}
		pluginWindows.add(new VSTPluginEditorWindow(this, plugin));
	}
}

void VSTChainEditor::closePluginWindow(VSTPluginEditorWindow* window)
{
	pluginWindows.removeObject(window);
}

void VSTChainEditor::buttonClicked(Button* button)
{
	if (button == &addButton) { showAddMenu(); return; }
	for (int i = 0; i < rows.size(); ++i)
	{
		auto* row = rows[i];
		if (button == &row->enabled) getChain()->setPluginEnabled(i, !getChain()->getPluginInfos()[i].enabled);
		else if (button == &row->name) showParameters(i);
		else if (button == &row->moveUp) getChain()->movePlugin(i, -1);
		else if (button == &row->moveDown) getChain()->movePlugin(i, 1);
		else if (button == &row->remove) getChain()->removePlugin(i);
		return;
	}
}

void VSTChainEditor::updateContentHeight()
{
	setSize(getWidth(), 30 + rows.size() * 28);
}

void VSTChainEditor::resized()
{
	auto r = getLocalBounds();
	addButton.setBounds(r.removeFromTop(26).reduced(0, 2));
	for (auto* row : rows)
	{
		auto line = r.removeFromTop(28).reduced(0, 2);
		row->enabled.setBounds(line.removeFromLeft(36));
		row->remove.setBounds(line.removeFromRight(26));
		row->moveDown.setBounds(line.removeFromRight(26));
		row->moveUp.setBounds(line.removeFromRight(26));
		row->name.setBounds(line);
	}
}

VSTPluginEditorWindow::VSTPluginEditorWindow(VSTChainEditor* owner, AudioPluginInstance* plugin) :
	DocumentWindow(plugin->getName(), LookAndFeel::getDefaultLookAndFeel().findColour(ResizableWindow::backgroundColourId),
		DocumentWindow::allButtons),
	owner(owner),
	plugin(plugin)
{
	setUsingNativeTitleBar(true);
	setResizable(true, true);
	setResizeLimits(240, 160, 8192, 8192);
	std::unique_ptr<AudioProcessorEditor> editor(plugin->createEditorIfNeeded());
	if (editor == nullptr) editor = std::make_unique<GenericAudioProcessorEditor>(*plugin);
	const int width = jlimit(240, 1600, editor->getWidth());
	const int height = jlimit(160, 1200, editor->getHeight());
	setContentOwned(editor.release(), true);
	centreWithSize(width, height);
	setVisible(true);
}

VSTPluginEditorWindow::~VSTPluginEditorWindow()
{
	setContentOwned(nullptr, false);
}

void VSTPluginEditorWindow::closeButtonPressed()
{
	if (owner != nullptr) owner->closePluginWindow(this);
	else delete this;
}
