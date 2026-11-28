/*
  ==============================================================================

	FixtureLibrary.h
	Created: 25 Nov 2026
	Author:  eightbit6510

  ==============================================================================
*/

#pragma once

class FixtureLibrary
{
public:
	juce_DeclareSingleton(FixtureLibrary, true);

	FixtureLibrary();
	~FixtureLibrary();

	File getLibraryFolder() const;
	File getIndexFile() const;

	void ensureFolderAndStarters();
	void rebuildIndex(bool forceFullScan = false);
	void reload();

	const Array<FixtureIndexEntry>& getIndex() const { return index; }
	Array<FixtureIndexEntry> search(const String& query) const;

	bool loadDefinition(const String& key, FixtureDefinition& out) const;
	bool loadDefinition(const FixtureIndexEntry& entry, FixtureDefinition& out) const;

	bool addOrUpdateDefinition(const FixtureDefinition& def);
	StringArray getManufacturerNames() const;
	StringArray getFixtureKeysForManufacturer(const String& manufacturer) const;
	StringArray getModeNames(const String& key) const;

private:
	Array<FixtureIndexEntry> index;
	HashMap<String, int> keyToIndex;

	void writeIndex() const;
	bool readIndex();
	void rebuildKeyMap();
	void addStarterFixtures();
	FixtureIndexEntry makeEntryFromDefinition(const FixtureDefinition& def, const File& file) const;
};
