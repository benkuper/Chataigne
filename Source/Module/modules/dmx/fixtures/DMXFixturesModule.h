/*
  ==============================================================================

	DMXFixturesModule.h
	Created: 25 Nov 2026
	Author:  eightbit6510

	Fixture-oriented control layer on top of an existing DMX module.
	Browse a local fixture library, patch fixtures with start addresses,
	expose named channels, and apply chart defaults.

  ==============================================================================
*/

#pragma once

class DMXFixturesModule :
	public Module,
	public BaseManager<DMXFixture>::ManagerListener
{
public:
	DMXFixturesModule();
	~DMXFixturesModule() override;

	TargetParameter* dmxModuleTarget;
	Trigger* reloadLibrary;
	Trigger* importGDTF;
	Trigger* applyAllDefaults;
	StringParameter* searchFilter;

	Factory<DMXFixture> fixtureFactory; // must outlive fixtures.managerFactory pointer
	DMXFixtureManager fixtures;

	DMXModule* getDMXModule() const;
	void refreshFixtureEnums();
	void rebuildFixtureFactory();
	void importGDTFFile();
	void autoPlaceFixture(DMXFixture* f);
	void assignUniqueAutoName(DMXFixture* f);

	void itemAdded(DMXFixture* f) override;
	void itemsAdded(Array<DMXFixture*> items) override;

	void onContainerParameterChangedInternal(Parameter* p) override;
	void onControllableFeedbackUpdateInternal(ControllableContainer* cc, Controllable* c) override;
	void afterLoadJSONDataInternal() override;

	static DMXFixturesModule* create() { return new DMXFixturesModule(); }
	String getDefaultTypeString() const override { return "DMX Fixtures"; }
};
