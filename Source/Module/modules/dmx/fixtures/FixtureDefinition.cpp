/*
  ==============================================================================

	FixtureDefinition.cpp
	Created: 25 Nov 2026
	Author:  eightbit6510

  ==============================================================================
*/

#include "Module/ModuleIncludes.h"

var FixtureChannelDef::toJSON() const
{
	auto* o = new DynamicObject();
	o->setProperty("name", name);
	o->setProperty("function", function);
	o->setProperty("default", defaultValue);
	o->setProperty("resolution", resolution);
	if (constant) o->setProperty("constant", true);
	return var(o);
}

FixtureChannelDef FixtureChannelDef::fromJSON(const var& data)
{
	FixtureChannelDef c;
	c.name = data.getProperty("name", "Channel").toString();
	c.function = data.getProperty("function", "").toString();
	c.defaultValue = (int)data.getProperty("default", 0);
	c.resolution = (int)data.getProperty("resolution", 8);
	c.constant = (bool)data.getProperty("constant", false);
	if (c.resolution != 16) c.resolution = 8;
	return c;
}

int FixtureModeDef::channelCount() const
{
	int n = 0;
	for (auto& c : channels) n += c.slotCount();
	return n;
}

var FixtureModeDef::toJSON() const
{
	auto* o = new DynamicObject();
	o->setProperty("name", name);
	var chans;
	for (auto& c : channels) chans.append(c.toJSON());
	o->setProperty("channels", chans);
	return var(o);
}

FixtureModeDef FixtureModeDef::fromJSON(const var& data)
{
	FixtureModeDef m;
	m.name = data.getProperty("name", "Default").toString();
	var chans = data.getProperty("channels", var());
	if (chans.isArray())
	{
		for (int i = 0; i < chans.size(); ++i)
			m.channels.add(FixtureChannelDef::fromJSON(chans[i]));
	}
	return m;
}

String FixtureDefinition::getKey() const
{
	if (key.isNotEmpty()) return key;
	return manufacturer.trim().toLowerCase().replaceCharacter(' ', '-') + "/" + name.trim().toLowerCase().replaceCharacter(' ', '-');
}

const FixtureModeDef* FixtureDefinition::getMode(const String& modeName) const
{
	for (auto& m : modes)
		if (m.name.equalsIgnoreCase(modeName)) return &m;
	if (modes.size() > 0) return &modes.getReference(0);
	return nullptr;
}

var FixtureDefinition::toJSON() const
{
	auto* o = new DynamicObject();
	o->setProperty("schemaVersion", schemaVersion);
	o->setProperty("manufacturer", manufacturer);
	o->setProperty("name", name);
	var modeList;
	for (auto& m : modes) modeList.append(m.toJSON());
	o->setProperty("modes", modeList);
	return var(o);
}

bool FixtureDefinition::fromJSON(const var& data)
{
	if (!data.isObject()) return false;
	schemaVersion = (int)data.getProperty("schemaVersion", 1);
	manufacturer = data.getProperty("manufacturer", "Generic").toString();
	name = data.getProperty("name", "Fixture").toString();
	key = data.getProperty("key", "").toString();
	modes.clear();
	var modeList = data.getProperty("modes", var());
	if (modeList.isArray())
	{
		for (int i = 0; i < modeList.size(); ++i)
			modes.add(FixtureModeDef::fromJSON(modeList[i]));
	}
	if (key.isEmpty()) key = getKey();
	return modes.size() > 0;
}

bool FixtureDefinition::loadFromFile(const File& f)
{
	if (!f.existsAsFile()) return false;
	var data = JSON::parse(f);
	if (!fromJSON(data)) return false;
	sourceFile = f;
	return true;
}

bool FixtureDefinition::saveToFile(const File& f) const
{
	f.getParentDirectory().createDirectory();
	return f.replaceWithText(JSON::toString(toJSON(), true));
}

var FixtureIndexEntry::toJSON() const
{
	auto* o = new DynamicObject();
	o->setProperty("key", key);
	o->setProperty("manufacturer", manufacturer);
	o->setProperty("name", name);
	o->setProperty("file", file.getFullPathName());
	o->setProperty("mtime", (int64)mtime);
	var modes;
	for (auto& m : modeNames) modes.append(m);
	o->setProperty("modes", modes);
	return var(o);
}

FixtureIndexEntry FixtureIndexEntry::fromJSON(const var& data)
{
	FixtureIndexEntry e;
	e.key = data.getProperty("key", "").toString();
	e.manufacturer = data.getProperty("manufacturer", "").toString();
	e.name = data.getProperty("name", "").toString();
	e.file = File(data.getProperty("file", "").toString());
	e.mtime = (int64)data.getProperty("mtime", 0);
	var modes = data.getProperty("modes", var());
	if (modes.isArray())
		for (int i = 0; i < modes.size(); ++i) e.modeNames.add(modes[i].toString());
	return e;
}
