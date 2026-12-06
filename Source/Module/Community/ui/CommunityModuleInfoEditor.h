/*
  ==============================================================================

	CommunityModuleInfoEditor.h
	Created: 29 Jan 2019 3:53:01pm
	Author:  bkupe

  ==============================================================================
*/

#pragma once

class CommunityModuleInfoEditor :
	public GenericControllableContainerEditor
{
public:
	CommunityModuleInfoEditor(CommunityModuleInfo * cmi, bool isRoot);
	~CommunityModuleInfoEditor();

	CommunityModuleInfo * cmi;
	Label statusBadge;
	Label urlLabel;
	Label versionsLabel;
	std::unique_ptr<TextEditor> description;
	std::unique_ptr<TriggerButtonUI> installBT;
	std::unique_ptr<TriggerButtonUI> uninstallBT;
	bool detailsBuilt = false;

	void ensureDetailsBuilt();
	void setCollapsed(bool  value, bool force = false, bool animate = true, bool doNotRebuild = false) override;

	void resetAndBuild() override {} //do nothing

	void updateVersionUI();
	void updateCollapsedChrome();

	void controllableFeedbackUpdate(Controllable * c) override;
	void resizedInternalHeader(Rectangle<int> &r) override;
	void resizedInternalContent(Rectangle<int> &r) override;

	void mouseDown(const MouseEvent &e) override;
};
