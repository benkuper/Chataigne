/*
  ==============================================================================

	FixtureDefinition.h
	Created: 25 Nov 2026
	Author:  eightbit6510

  ==============================================================================
*/

#pragma once

struct FixtureChannelDef
{
	String name;
	String function;
	int defaultValue = 0;
	int resolution = 8; // 8 or 16 (16 occupies two DMX slots)
	bool constant = false;

	int slotCount() const { return resolution >= 16 ? 2 : 1; }

	var toJSON() const;
	static FixtureChannelDef fromJSON(const var& data);
};

struct FixtureModeDef
{
	String name;
	Array<FixtureChannelDef> channels;

	int channelCount() const; // DMX slot count including 16-bit pairs
	var toJSON() const;
	static FixtureModeDef fromJSON(const var& data);
};

struct FixtureDefinition
{
	int schemaVersion = 1;
	String manufacturer;
	String name;
	String key; // manufacturer/name
	Array<FixtureModeDef> modes;
	File sourceFile;

	String getKey() const;
	const FixtureModeDef* getMode(const String& modeName) const;
	var toJSON() const;
	bool fromJSON(const var& data);
	bool loadFromFile(const File& f);
	bool saveToFile(const File& f) const;
};

struct FixtureIndexEntry
{
	String key;
	String manufacturer;
	String name;
	StringArray modeNames;
	File file;
	int64 mtime = 0;

	var toJSON() const;
	static FixtureIndexEntry fromJSON(const var& data);
};
