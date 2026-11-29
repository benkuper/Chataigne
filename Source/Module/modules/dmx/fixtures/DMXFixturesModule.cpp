/*
  ==============================================================================

	DMXFixturesModule.cpp
	Created: 25 Nov 2026
	Author:  eightbit6510

  ==============================================================================
*/

#include "Module/ModuleIncludes.h"

DMXFixturesModule::DMXFixturesModule() :
	Module(getDefaultTypeString())
{
	canHandleRouteValues = false;
	includeValuesInSave = true;
	alwaysShowValues = true;
	valuesCC.saveAndLoadRecursiveData = true;

	dmxModuleTarget = moduleParams.addTargetParameter("DMX Module", "The DMX module used to send values for patched fixtures", ModuleManager::getInstance());
	dmxModuleTarget->targetType = TargetParameter::CONTAINER;
	dmxModuleTarget->maxDefaultSearchLevel = 0;
	dmxModuleTarget->typesFilter.add("DMX");

	searchFilter = moduleParams.addStringParameter("Library Search", "Filter the Add Fixture menu by manufacturer or name", "");
	reloadLibrary = moduleParams.addTrigger("Reload Library", "Rescan Documents/Chataigne/fixtures and refresh fixture lists");
	importGDTF = moduleParams.addTrigger("Import GDTF", "Import a .gdtf fixture file into the local library");
	applyAllDefaults = moduleParams.addTrigger("Apply All Defaults", "Send chart defaults for every patched fixture");

	// Fixtures live under Values so channels are mapping destinations.
	valuesCC.addChildControllableContainer(&fixtures);
	fixtures.addBaseManagerListener(this);

	for (auto& m : ModuleManager::getInstance()->getItemsWithType<DMXModule>())
	{
		dmxModuleTarget->setValueFromTarget(m);
		break;
	}

	FixtureLibrary::getInstance();
	rebuildFixtureFactory();
	fixtures.managerFactory = &fixtureFactory;

	defManager->add(CommandDefinition::createDef(this, "", "Set Value", &GenericControllableCommand::create, CommandContext::BOTH)
		->addParam("action", GenericControllableCommand::SET_VALUE)
		->addParam("root", (int64)&valuesCC)
		->addParam("labelLevel", 3));
	defManager->add(CommandDefinition::createDef(this, "", "Go to Value", &GenericControllableCommand::create, CommandContext::BOTH)
		->addParam("action", GenericControllableCommand::GO_TO_VALUE)
		->addParam("root", (int64)&valuesCC)
		->addParam("labelLevel", 3));

	setupIOConfiguration(false, true);
}

DMXFixturesModule::~DMXFixturesModule()
{
	fixtures.removeBaseManagerListener(this);
	fixtures.managerFactory = nullptr;
}

DMXModule* DMXFixturesModule::getDMXModule() const
{
	return dynamic_cast<DMXModule*>(dmxModuleTarget->targetContainer.get());
}

void DMXFixturesModule::rebuildFixtureFactory()
{
	fixtureFactory.defs.clear();

	auto& lib = FixtureLibrary::getInstance()->getIndex();
	String filter = searchFilter != nullptr ? searchFilter->stringValue().trim().toLowerCase() : String();

	for (auto& e : lib)
	{
		if (filter.isNotEmpty()
			&& !e.manufacturer.toLowerCase().contains(filter)
			&& !e.name.toLowerCase().contains(filter)
			&& !e.key.toLowerCase().contains(filter))
		{
			continue;
		}

		auto* o = new DynamicObject();
		o->setProperty("fixtureKey", e.key);
		if (e.modeNames.size() > 0) o->setProperty("modeName", e.modeNames[0]);
		var params(o);

		fixtureFactory.defs.add(FactorySimpleParametricDefinition<DMXFixture>::createDef(
			e.manufacturer,
			e.name,
			[](var p) { return new DMXFixture(p); },
			params));
	}

	fixtureFactory.buildPopupMenu();
}

void DMXFixturesModule::refreshFixtureEnums()
{
	rebuildFixtureFactory();

	for (auto* f : fixtures.items)
	{
		f->setFixturesModule(this);
		f->rebuildFixtureOptions();
	}
}

void DMXFixturesModule::importGDTFFile()
{
	auto* chooser = new FileChooser("Import GDTF fixture", FixtureLibrary::getInstance()->getLibraryFolder(), "*.gdtf");
	chooser->launchAsync(FileBrowserComponent::openMode | FileBrowserComponent::canSelectFiles,
		[safeThis = WeakReference<ControllableContainer>(this)](const FileChooser& fc)
		{
			File f = fc.getResult();
			if (!f.existsAsFile()) return;
			if (safeThis == nullptr) return;

			auto* module = dynamic_cast<DMXFixturesModule*>(safeThis.get());
			if (module == nullptr) return;

			FixtureDefinition def;
			String error;
			if (!GDTFImporter::importFile(f, def, &error))
			{
				NLOGERROR(module->niceName, "GDTF import failed: " << error);
				return;
			}

			if (!FixtureLibrary::getInstance()->addOrUpdateDefinition(def))
			{
				NLOGERROR(module->niceName, "Could not save imported fixture");
				return;
			}

			NLOG(module->niceName, "Imported " << def.manufacturer << " / " << def.name << " (" << def.modes.size() << " modes)");
			module->refreshFixtureEnums();
		});
}

void DMXFixturesModule::autoPlaceFixture(DMXFixture* f)
{
	if (f == nullptr) return;

	const int footprint = jmax(1, f->getFootprint());
	ControllableContainer* univ = f->universe->targetContainer.get();
	const int start = f->startAddress->intValue();
	const int end = start + footprint - 1;

	auto overlaps = [&](DMXFixture* other)
	{
		if (other == nullptr || other == f) return false;
		if (other->universe->targetContainer.get() != univ) return false;
		const int oStart = other->startAddress->intValue();
		const int oEnd = oStart + jmax(1, other->getFootprint()) - 1;
		return start <= oEnd && oStart <= end;
	};

	bool conflict = false;
	for (auto* o : fixtures.items)
	{
		if (overlaps(o))
		{
			conflict = true;
			break;
		}
	}

	if (!conflict) return;

	int next = 1;
	for (auto* o : fixtures.items)
	{
		if (o == f) continue;
		if (o->universe->targetContainer.get() != univ) continue;
		next = jmax(next, o->startAddress->intValue() + jmax(1, o->getFootprint()));
	}

	f->startAddress->setValue(jlimit(1, 512, next));
}

namespace
{
	// ControllableContainer::getUniqueNameInContainer increments a trailing
	// number ("LEDBeam 200" → "LEDBeam 201"). That is wrong for fixture model
	// names; detect it so we can append " 1", " 2", … instead.
	bool isTrailingDigitBumpOf(const String& original, const String& candidate)
	{
		StringArray a, b;
		a.addTokens(original, " ", "");
		b.addTokens(candidate, " ", "");
		if (a.size() < 2 || a.size() != b.size()) return false;

		for (int i = 0; i < a.size() - 1; ++i)
			if (!a[i].equalsIgnoreCase(b[i])) return false;

		const String& at = a[a.size() - 1];
		const String& bt = b[b.size() - 1];
		if (!at.containsOnly("0123456789") || !bt.containsOnly("0123456789")) return false;
		return at.getIntValue() != bt.getIntValue();
	}
}

void DMXFixturesModule::assignUniqueAutoName(DMXFixture* f)
{
	if (f == nullptr) return;

	const String def = f->getDefaultBaseName();
	const bool frameworkBumped = isTrailingDigitBumpOf(def, f->niceName)
		|| isTrailingDigitBumpOf(def, f->autoGeneratedName);

	// Treat OrganicUI's digit-increment of the model name as auto, not custom.
	const bool keepCustom = f->hasCustomName() && !frameworkBumped
		&& !f->niceName.equalsIgnoreCase(def);
	const String base = keepCustom ? f->niceName : def;

	String unique = base;
	int n = 1;

	auto nameTaken = [&](const String& candidate)
	{
		for (auto* o : fixtures.items)
		{
			if (o == f) continue;
			if (o->niceName.equalsIgnoreCase(candidate)) return true;
		}
		return false;
	};

	while (nameTaken(unique))
		unique = base + " " + String(n++);

	if (keepCustom) f->setNiceName(unique);
	else f->setAutoNiceName(unique);
}

void DMXFixturesModule::itemAdded(DMXFixture* f)
{
	f->setFixturesModule(this);
	f->rebuildFixtureOptions();

	if (!isCurrentlyLoadingData && !fixtures.isCurrentlyLoadingData)
	{
		autoPlaceFixture(f);
		assignUniqueAutoName(f);
	}
}

void DMXFixturesModule::itemsAdded(Array<DMXFixture*> items)
{
	for (auto* f : items) itemAdded(f);
}

void DMXFixturesModule::onContainerParameterChangedInternal(Parameter* p)
{
	Module::onContainerParameterChangedInternal(p);

	if (p == dmxModuleTarget)
	{
		for (auto* f : fixtures.items)
			f->setFixturesModule(this);
	}
}

void DMXFixturesModule::onControllableFeedbackUpdateInternal(ControllableContainer* cc, Controllable* c)
{
	Module::onControllableFeedbackUpdateInternal(cc, c);

	if (c == searchFilter)
	{
		rebuildFixtureFactory();
		return;
	}

	if (c == reloadLibrary)
	{
		FixtureLibrary::getInstance()->rebuildIndex(true);
		refreshFixtureEnums();
	}
	else if (c == importGDTF)
	{
		importGDTFFile();
	}
	else if (c == applyAllDefaults)
	{
		for (auto* f : fixtures.items) f->sendAllDefaults();
	}
}

void DMXFixturesModule::afterLoadJSONDataInternal()
{
	Module::afterLoadJSONDataInternal();
	FixtureLibrary::getInstance()->reload();
	rebuildFixtureFactory();
	for (auto* f : fixtures.items)
	{
		f->setFixturesModule(this);
		f->rebuildFixtureOptions();
	}
}
