/*
  ==============================================================================

	DMXFixture.cpp
	Created: 25 Nov 2026
	Author:  eightbit6510

  ==============================================================================
*/

#include "Module/ModuleIncludes.h"

DMXFixture::DMXFixture(var params) :
	BaseItem(getTypeString(), false, false),
	channelsCC("Channels")
{
	itemDataType = "DMX Fixture";
	nameCanBeChangedByUser = true;

	pendingFixtureKey = params.getProperty("fixtureKey", "").toString();
	pendingModeName = params.getProperty("modeName", "").toString();

	fixtureKey = addEnumParameter("Fixture", "Fixture type from the local library");
	modeName = addEnumParameter("Mode", "DMX mode / personality");
	startAddress = addIntParameter("Start Address", "First DMX channel for this fixture", 1, 1, 512);
	universe = addTargetParameter("Universe", "Output universe on the linked DMX module", nullptr);
	universe->targetType = TargetParameter::CONTAINER;
	universe->maxDefaultSearchLevel = 0;
	universe->showParentNameInEditor = false;
	// Without a bound DMX module the root is the whole project, and search
	// level 0 then lists only the top containers. The output universe never
	// appears there.
	universe->customGetTargetContainerFunc = [this](ControllableContainer*, std::function<void(ControllableContainer*)> callback)
	{
		chooseOutputUniverse(callback);
	};

	applyDefaultsOnLoad = addBoolParameter("Apply Defaults On Load", "Send chart default values when the fixture is loaded or rebuilt", true);
	rawDMXValues = addBoolParameter("Raw DMX Values", "If enabled, channel parameters use raw DMX integers (0-255 / 0-65535). If disabled (default), channels are 0-1 floats so mappings use the full 8/16-bit range.", false);
	applyDefaults = addTrigger("Apply Defaults", "Send default DMX values from the fixture chart");

	channelsCC.saveAndLoadRecursiveData = true;
	addChildControllableContainer(&channelsCC);
}

DMXFixture::~DMXFixture()
{
}

void DMXFixture::chooseOutputUniverse(std::function<void(ControllableContainer*)> callback)
{
	DMXModule* dmx = fixturesModule != nullptr ? fixturesModule->getDMXModule() : nullptr;
	if (dmx == nullptr)
	{
		if (callback != nullptr) callback(nullptr);
		return;
	}

	universe->setRootContainer(&dmx->outputUniverseManager, false, false);
	universeChooser.reset(new ContainerChooserPopupMenu(&dmx->outputUniverseManager, 0, 0,
		[](ControllableContainer* cc) { return dynamic_cast<DMXUniverseItem*>(cc) != nullptr; },
		StringArray(), StringArray(), false, universe->targetContainer.get()));
	universeChooser->showAndGetContainer(callback);
}

void DMXFixture::setFixturesModule(DMXFixturesModule* m)
{
	fixturesModule = m;

	if (DMXModule* dmx = fixturesModule != nullptr ? fixturesModule->getDMXModule() : nullptr)
	{
		// Don't force-clear ghost/value here; that produces "Link is broken : /universe"
		// when a duplicated target address was resolved against the engine root.
		universe->setRootContainer(&dmx->outputUniverseManager, false, false);
		universe->tryFixBrokenLink();

		if (universe->targetContainer == nullptr && dmx->outputUniverseManager.items.size() > 0)
			universe->setValueFromTarget(dmx->outputUniverseManager.items[0]);

		universe->clearWarning();
	}
	else
	{
		universe->setRootContainer(nullptr, false, false);
	}

	rebuildFixtureOptions();
}

void DMXFixture::rebuildFixtureOptions()
{
	String previousData = pendingFixtureKey.isNotEmpty() ? pendingFixtureKey
		: (fixtureKey != nullptr ? fixtureKey->getValueData().toString() : String());
	fixtureKey->clearOptions();

	auto& lib = FixtureLibrary::getInstance()->getIndex();
	for (auto& e : lib)
		fixtureKey->addOption(e.manufacturer + " / " + e.name, e.key, false);

	if (fixtureKey->enumValues.size() > 0)
	{
		bool found = false;
		if (previousData.isNotEmpty())
			found = fixtureKey->setValueWithData(previousData, true, true);

		if (!found)
			fixtureKey->setValueAtIndex(0, true, true);
	}

	pendingFixtureKey = {};
	rebuildModeOptions();
}

void DMXFixture::rebuildModeOptions()
{
	String previous = pendingModeName.isNotEmpty() ? pendingModeName
		: (modeName != nullptr ? modeName->getValueKey() : String());
	modeName->clearOptions();

	String key = fixtureKey->getValueData().toString();
	StringArray modes = FixtureLibrary::getInstance()->getModeNames(key);
	for (auto& m : modes) modeName->addOption(m, m, false);

	if (modeName->enumValues.size() > 0)
	{
		if (previous.isNotEmpty() && modeName->getIndexForKey(previous) >= 0)
			modeName->setValueWithKey(previous, true, true);
		else
			modeName->setValueAtIndex(0, true, true);
	}

	pendingModeName = {};
	rebuildChannels();
}

bool DMXFixture::ensureDefinitionLoaded()
{
	String key = fixtureKey->getValueData().toString();
	if (key.isEmpty()) return false;
	if (definitionLoaded && cachedDefinition.getKey() == key) return true;
	definitionLoaded = FixtureLibrary::getInstance()->loadDefinition(key, cachedDefinition);
	return definitionLoaded;
}

int DMXFixture::getFootprint() const
{
	if (channelResolutions.size() > 0)
	{
		int n = 0;
		for (auto r : channelResolutions) n += (r >= 16 ? 2 : 1);
		return n;
	}

	if (!definitionLoaded) return 0;
	const FixtureModeDef* mode = cachedDefinition.getMode(modeName->getValueData().toString());
	return mode != nullptr ? mode->channelCount() : 0;
}

String DMXFixture::getDefaultBaseName() const
{
	if (definitionLoaded)
		return cachedDefinition.manufacturer + " " + cachedDefinition.name;
	return "Fixture";
}

bool DMXFixture::hasCustomName() const
{
	return autoGeneratedName.isNotEmpty() && niceName != autoGeneratedName;
}

void DMXFixture::setAutoNiceName(const String& name)
{
	autoGeneratedName = name;
	setNiceName(name);
}

void DMXFixture::rebuildChannels(bool preserveValues)
{
	// When toggling Raw DMX Values, keep the same physical levels via 0-1 snapshot.
	Array<float> preservedNorm;
	if (preserveValues)
	{
		for (int i = 0; i < channelParams.size(); ++i)
		{
			Parameter* p = channelParams[i];
			int maxV = channelResolutions[i] >= 16 ? 65535 : 255;
			if (p->type == Controllable::INT)
				preservedNorm.add(maxV > 0 ? (float)p->intValue() / (float)maxV : 0.f);
			else
				preservedNorm.add(jlimit(0.f, 1.f, p->floatValue()));
		}
	}

	channelsCC.clear();
	channelParams.clear();
	channelOffsets.clear();
	channelResolutions.clear();
	definitionLoaded = false;

	if (!ensureDefinitionLoaded()) return;

	const FixtureModeDef* mode = cachedDefinition.getMode(modeName->getValueData().toString());
	if (mode == nullptr) return;

	const bool raw = rawDMXValues->boolValue();
	int offset = 0;
	for (int ci = 0; ci < mode->channels.size(); ++ci)
	{
		const auto& ch = mode->channels.getReference(ci);
		int maxV = ch.resolution >= 16 ? 65535 : 255;
		String desc = ch.function.isNotEmpty() ? ch.function : ch.name;

		float normDefault = maxV > 0 ? (float)ch.defaultValue / (float)maxV : 0.f;
		float norm = (preserveValues && ci < preservedNorm.size()) ? preservedNorm[ci] : normDefault;

		Parameter* p = nullptr;
		if (raw)
		{
			int rawVal = (int)std::round(jlimit(0.f, 1.f, norm) * (float)maxV);
			p = channelsCC.addIntParameter(ch.name, desc, rawVal, 0, maxV);
		}
		else
		{
			p = channelsCC.addFloatParameter(ch.name, desc, jlimit(0.f, 1.f, norm), 0.f, 1.f);
		}

		if (ch.constant) p->setControllableFeedbackOnly(true);
		channelParams.add(p);
		channelOffsets.add(offset);
		channelResolutions.add(ch.resolution);
		offset += ch.slotCount();
	}

	// Keep user-chosen names; only refresh auto names (with uniqueness).
	if (!hasCustomName())
	{
		if (fixturesModule != nullptr)
			fixturesModule->assignUniqueAutoName(this);
		else
			setAutoNiceName(getDefaultBaseName());
	}

	if (preserveValues)
		sendAllCurrentValues();
	else if (applyDefaultsOnLoad->boolValue())
		sendAllDefaults();
}

void DMXFixture::sendChannelToDMX(Parameter* p)
{
	if (fixturesModule == nullptr) return;
	DMXModule* dmx = fixturesModule->getDMXModule();
	if (dmx == nullptr) return;

	DMXUniverse* u = dynamic_cast<DMXUniverse*>(universe->targetContainer.get());
	if (u == nullptr) return;

	int idx = channelParams.indexOf(dynamic_cast<Parameter*>(p));
	if (idx < 0) return;

	int absChannel = startAddress->intValue() + channelOffsets[idx];
	int resolution = channelResolutions[idx];
	int maxV = resolution >= 16 ? 65535 : 255;

	int value = rawDMXValues->boolValue()
		? p->intValue()
		: (int)std::round(jlimit(0.0, 1.0, (double)p->floatValue()) * (double)maxV);

	if (resolution >= 16)
		dmx->send16BitDMXValue(u, absChannel, value, DMXByteOrder::MSB);
	else
		dmx->sendDMXValue(u, absChannel, (uint8)jlimit(0, 255, value));
}

void DMXFixture::sendAllDefaults()
{
	if (!ensureDefinitionLoaded()) return;
	const FixtureModeDef* mode = cachedDefinition.getMode(modeName->getValueData().toString());
	if (mode == nullptr) return;

	const bool raw = rawDMXValues->boolValue();
	for (int i = 0; i < channelParams.size() && i < mode->channels.size(); ++i)
	{
		int maxV = channelResolutions[i] >= 16 ? 65535 : 255;
		int def = mode->channels[i].defaultValue;
		if (raw)
			channelParams[i]->setValue(def);
		else
			channelParams[i]->setValue(maxV > 0 ? (float)def / (float)maxV : 0.f);
		sendChannelToDMX(channelParams[i]);
	}
}

void DMXFixture::sendAllCurrentValues()
{
	for (auto* p : channelParams) sendChannelToDMX(p);
}

var DMXFixture::getJSONData(bool includeNonOverriden)
{
	var data = BaseItem::getJSONData(includeNonOverriden);

	// Factory lookups use manufacturer/name; BaseItem would otherwise save type as "DMX Fixture".
	if (ensureDefinitionLoaded())
	{
		data.getDynamicObject()->setProperty("type", cachedDefinition.name);
		data.getDynamicObject()->setProperty("extendedType", cachedDefinition.manufacturer + "/" + cachedDefinition.name);
	}

	if (autoGeneratedName.isNotEmpty())
		data.getDynamicObject()->setProperty("autoGeneratedName", autoGeneratedName);

	return data;
}

void DMXFixture::loadJSONDataItemInternal(var data)
{
	autoGeneratedName = data.getProperty("autoGeneratedName", "").toString();
}

void DMXFixture::onContainerParameterChangedInternal(Parameter* p)
{
	BaseItem::onContainerParameterChangedInternal(p);

	if (p == fixtureKey)
	{
		definitionLoaded = false;
		rebuildModeOptions();
	}
	else if (p == modeName)
	{
		rebuildChannels();
	}
	else if (p == rawDMXValues)
	{
		rebuildChannels(true);
	}
	else if (p == startAddress)
	{
		sendAllCurrentValues();
	}
}

void DMXFixture::onControllableFeedbackUpdateInternal(ControllableContainer* cc, Controllable* c)
{
	BaseItem::onControllableFeedbackUpdateInternal(cc, c);

	if (c == applyDefaults)
	{
		sendAllDefaults();
		return;
	}

	if (cc == &channelsCC)
	{
		if (Parameter* p = dynamic_cast<Parameter*>(c))
			sendChannelToDMX(p);
	}
}

void DMXFixture::afterLoadJSONDataInternal()
{
	BaseItem::afterLoadJSONDataInternal();
	String loadedName = niceName;
	String loadedAuto = autoGeneratedName;
	rebuildFixtureOptions();
	autoGeneratedName = loadedAuto;
	if (loadedName.isNotEmpty())
	{
		setNiceName(loadedName);
		if (autoGeneratedName.isEmpty()) autoGeneratedName = loadedName;
	}
}

DMXFixtureManager::DMXFixtureManager() :
	BaseManager("Fixtures")
{
	itemDataType = "DMX Fixture";
	selectItemWhenCreated = false;
}

DMXFixture* DMXFixtureManager::createItemFromData(var data)
{
	if (managerFactory != nullptr)
	{
		String extendedType = data.getProperty("extendedType", "").toString();
		if (extendedType.isNotEmpty())
		{
			if (BaseFactoryDefinition<DMXFixture>* def = managerFactory->getDefFromExtendedType(extendedType))
				return managerFactory->create(def);
		}

		String type = data.getProperty("type", "").toString();
		if (type.isNotEmpty() && type != "DMX Fixture")
		{
			for (auto& d : managerFactory->defs)
			{
				if (d->type == type)
					return managerFactory->create(d);
			}
		}
	}

	// Duplicate / legacy data: clone without factory type lookup.
	return new DMXFixture();
}

void DMXFixtureManager::askForDuplicateItem(BaseItem* item)
{
	if (!userCanAddItemsManually) return;

	DMXFixture* src = dynamic_cast<DMXFixture*>(item);
	ControllableContainer* srcUniverse = (src != nullptr && src->universe != nullptr)
		? src->universe->targetContainer.get() : nullptr;

	var data = item->getJSONData();
	data.getDynamicObject()->setProperty("index", items.indexOf(src) + 1);
	data.getDynamicObject()->removeProperty("autoGeneratedName");

	// Drop the saved universe target: it is stored relative to the DMX universe
	// manager and resolves as a broken "/universe" link against the engine root
	// before setFixturesModule rebinds the TargetParameter.
	if (Array<var>* params = data.getProperty("parameters", var()).getArray())
	{
		for (int i = params->size() - 1; i >= 0; --i)
		{
			String addr = params->getReference(i).getProperty("controlAddress", "").toString();
			if (addr.fromLastOccurrenceOf("/", false, false).equalsIgnoreCase("universe")
				|| addr.equalsIgnoreCase("/universe")
				|| addr.equalsIgnoreCase("universe"))
			{
				params->remove(i);
			}
		}
	}

	DMXFixture* created = addItemFromData(data);
	if (created == nullptr) return;

	if (srcUniverse != nullptr)
	{
		created->universe->setValueFromTarget(srcUniverse);
		created->universe->clearWarning();
	}
}
