/*
  ==============================================================================

	FixtureLibrary.cpp
	Created: 25 Nov 2026
	Author:  eightbit6510

  ==============================================================================
*/

#include "Module/ModuleIncludes.h"

juce_ImplementSingleton(FixtureLibrary);

FixtureLibrary::FixtureLibrary()
{
	ensureFolderAndStarters();
	reload();
}

FixtureLibrary::~FixtureLibrary()
{
	clearSingletonInstance();
}

File FixtureLibrary::getLibraryFolder() const
{
	return File::getSpecialLocation(File::userDocumentsDirectory).getChildFile("Chataigne/fixtures");
}

File FixtureLibrary::getIndexFile() const
{
	return getLibraryFolder().getChildFile("library.json");
}

void FixtureLibrary::ensureFolderAndStarters()
{
	File folder = getLibraryFolder();
	folder.createDirectory();
	if (!folder.getChildFile("generic").isDirectory() || folder.getChildFile("generic").getNumberOfChildFiles(File::findFiles) == 0)
		addStarterFixtures();
}

void FixtureLibrary::addStarterFixtures()
{
	auto writeFixture = [this](const String& manufacturer, const String& name, std::function<void(FixtureDefinition&)> fill)
	{
		FixtureDefinition def;
		def.manufacturer = manufacturer;
		def.name = name;
		fill(def);
		def.key = def.getKey();
		File f = getLibraryFolder().getChildFile(manufacturer.toLowerCase().replaceCharacter(' ', '-'))
			.getChildFile(name.toLowerCase().replaceCharacter(' ', '-') + ".json");
		def.saveToFile(f);
	};

	writeFixture("Generic", "RGB PAR", [](FixtureDefinition& d)
	{
		FixtureModeDef m;
		m.name = "3ch";
		m.channels.add({ "Red", "ColorAdd_R", 0, 8 });
		m.channels.add({ "Green", "ColorAdd_G", 0, 8 });
		m.channels.add({ "Blue", "ColorAdd_B", 0, 8 });
		d.modes.add(m);

		FixtureModeDef m4;
		m4.name = "4ch";
		m4.channels.add({ "Red", "ColorAdd_R", 0, 8 });
		m4.channels.add({ "Green", "ColorAdd_G", 0, 8 });
		m4.channels.add({ "Blue", "ColorAdd_B", 0, 8 });
		m4.channels.add({ "Dimmer", "Dimmer", 0, 8 });
		d.modes.add(m4);
	});

	writeFixture("Generic", "Dimmer", [](FixtureDefinition& d)
	{
		FixtureModeDef m;
		m.name = "1ch";
		m.channels.add({ "Dimmer", "Dimmer", 0, 8 });
		d.modes.add(m);
	});

	writeFixture("Generic", "RGBW PAR", [](FixtureDefinition& d)
	{
		FixtureModeDef m;
		m.name = "4ch";
		m.channels.add({ "Red", "ColorAdd_R", 0, 8 });
		m.channels.add({ "Green", "ColorAdd_G", 0, 8 });
		m.channels.add({ "Blue", "ColorAdd_B", 0, 8 });
		m.channels.add({ "White", "ColorAdd_W", 0, 8 });
		d.modes.add(m);
	});

	writeFixture("Generic", "Moving Head", [](FixtureDefinition& d)
	{
		FixtureModeDef m;
		m.name = "8ch";
		m.channels.add({ "Pan", "Pan", 127, 8 });
		m.channels.add({ "Tilt", "Tilt", 127, 8 });
		m.channels.add({ "Dimmer", "Dimmer", 0, 8 });
		m.channels.add({ "Red", "ColorAdd_R", 0, 8 });
		m.channels.add({ "Green", "ColorAdd_G", 0, 8 });
		m.channels.add({ "Blue", "ColorAdd_B", 0, 8 });
		m.channels.add({ "Strobe", "Shutter1Strobe", 0, 8 });
		m.channels.add({ "Reset", "FixtureGlobalReset", 0, 8, true });
		d.modes.add(m);

		FixtureModeDef m16;
		m16.name = "10ch-16bit";
		m16.channels.add({ "Pan", "Pan", 32767, 16 });
		m16.channels.add({ "Tilt", "Tilt", 32767, 16 });
		m16.channels.add({ "Dimmer", "Dimmer", 0, 8 });
		m16.channels.add({ "Red", "ColorAdd_R", 0, 8 });
		m16.channels.add({ "Green", "ColorAdd_G", 0, 8 });
		m16.channels.add({ "Blue", "ColorAdd_B", 0, 8 });
		d.modes.add(m16);
	});

	writeFixture("Generic", "Strobe", [](FixtureDefinition& d)
	{
		FixtureModeDef m;
		m.name = "2ch";
		m.channels.add({ "Dimmer", "Dimmer", 0, 8 });
		m.channels.add({ "Strobe", "Shutter1Strobe", 0, 8 });
		d.modes.add(m);
	});
}

FixtureIndexEntry FixtureLibrary::makeEntryFromDefinition(const FixtureDefinition& def, const File& file) const
{
	FixtureIndexEntry e;
	e.key = def.getKey();
	e.manufacturer = def.manufacturer;
	e.name = def.name;
	e.file = file;
	e.mtime = file.getLastModificationTime().toMilliseconds();
	for (auto& m : def.modes) e.modeNames.add(m.name);
	return e;
}

void FixtureLibrary::rebuildKeyMap()
{
	keyToIndex.clear();
	for (int i = 0; i < index.size(); ++i)
		keyToIndex.set(index[i].key, i);
}

void FixtureLibrary::writeIndex() const
{
	auto* root = new DynamicObject();
	root->setProperty("schemaVersion", 1);
	var items;
	for (auto& e : index) items.append(e.toJSON());
	root->setProperty("fixtures", items);
	getIndexFile().replaceWithText(JSON::toString(var(root), true));
}

bool FixtureLibrary::readIndex()
{
	File f = getIndexFile();
	if (!f.existsAsFile()) return false;
	var data = JSON::parse(f);
	if (!data.isObject()) return false;
	index.clear();
	var items = data.getProperty("fixtures", var());
	if (!items.isArray()) return false;
	for (int i = 0; i < items.size(); ++i)
		index.add(FixtureIndexEntry::fromJSON(items[i]));
	rebuildKeyMap();
	return index.size() > 0;
}

void FixtureLibrary::rebuildIndex(bool forceFullScan)
{
	Array<FixtureIndexEntry> oldIndex = index;
	HashMap<String, FixtureIndexEntry> oldByPath;
	if (!forceFullScan)
	{
		for (auto& e : oldIndex)
			oldByPath.set(e.file.getFullPathName(), e);
	}

	index.clear();
	Array<File> files;
	getLibraryFolder().findChildFiles(files, File::findFiles, true, "*.json");

	for (auto& f : files)
	{
		if (f.getFileName() == "library.json") continue;

		if (!forceFullScan && oldByPath.contains(f.getFullPathName()))
		{
			auto prev = oldByPath[f.getFullPathName()];
			if (prev.mtime == f.getLastModificationTime().toMilliseconds())
			{
				index.add(prev);
				continue;
			}
		}

		FixtureDefinition def;
		if (!def.loadFromFile(f)) continue;
		index.add(makeEntryFromDefinition(def, f));
	}

	rebuildKeyMap();
	writeIndex();
	LOG("Fixture library indexed " << index.size() << " fixtures in " << getLibraryFolder().getFullPathName());
}

void FixtureLibrary::reload()
{
	if (!readIndex()) rebuildIndex(true);
	else
	{
		// Soft refresh for new/changed files
		rebuildIndex(false);
	}
}

Array<FixtureIndexEntry> FixtureLibrary::search(const String& query) const
{
	String q = query.trim().toLowerCase();
	Array<FixtureIndexEntry> result;
	for (auto& e : index)
	{
		if (q.isEmpty()
			|| e.name.toLowerCase().contains(q)
			|| e.manufacturer.toLowerCase().contains(q)
			|| e.key.toLowerCase().contains(q))
		{
			result.add(e);
		}
	}
	return result;
}

bool FixtureLibrary::loadDefinition(const String& key, FixtureDefinition& out) const
{
	if (!keyToIndex.contains(key)) return false;
	return loadDefinition(index.getReference(keyToIndex[key]), out);
}

bool FixtureLibrary::loadDefinition(const FixtureIndexEntry& entry, FixtureDefinition& out) const
{
	return out.loadFromFile(entry.file);
}

bool FixtureLibrary::addOrUpdateDefinition(const FixtureDefinition& def)
{
	File f = getLibraryFolder()
		.getChildFile(def.manufacturer.toLowerCase().replaceCharacter(' ', '-'))
		.getChildFile(def.name.toLowerCase().replaceCharacter(' ', '-') + ".json");
	if (!def.saveToFile(f)) return false;
	rebuildIndex(false);
	return true;
}

StringArray FixtureLibrary::getManufacturerNames() const
{
	StringArray names;
	for (auto& e : index)
		if (!names.contains(e.manufacturer, true)) names.add(e.manufacturer);
	names.sort(false);
	return names;
}

StringArray FixtureLibrary::getFixtureKeysForManufacturer(const String& manufacturer) const
{
	StringArray keys;
	for (auto& e : index)
		if (e.manufacturer.equalsIgnoreCase(manufacturer))
			keys.add(e.key);
	return keys;
}

StringArray FixtureLibrary::getModeNames(const String& key) const
{
	if (!keyToIndex.contains(key)) return {};
	return index.getReference(keyToIndex[key]).modeNames;
}
