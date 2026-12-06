/*
  ==============================================================================

	CommunityModuleManagerEditor.h
	Created: 6 Dec 2026
	Author:  bkupe

  ==============================================================================
*/

#pragma once

class CommunityModuleManagerEditor :
	public GenericManagerEditor<CommunityModuleInfo>,
	public Timer
{
public:
	enum CatalogFilter { ALL = 0, INSTALLED, AVAILABLE };

	CommunityModuleManagerEditor(CommunityModuleManager* manager, bool isRoot);
	~CommunityModuleManagerEditor();

	CommunityModuleManager* cManager;
	CatalogFilter catalogFilter = ALL;
	int updateItemCount = 0;
	bool waitingForFetch = false;

	TextButton allBT;
	TextButton installedBT;
	TextButton availableBT;

	Rectangle<int> updatesHeaderBounds;
	Rectangle<int> catalogHeaderBounds;

	void setCatalogFilter(CatalogFilter f);
	bool matchesCatalogFilter(CommunityModuleInfo* info) const;
	bool isUpdateCandidate(CommunityModuleInfo* info) const;

	void requestRebuild(bool immediate = false);
	void timerCallback() override;

	void resetAndBuild() override;
	InspectableEditor* addEditorUI(ControllableContainer* cc, bool resize = false) override;

	void paint(Graphics& g) override;
	void resizedInternalHeader(Rectangle<int>& r) override;
	void resizedInternalContent(Rectangle<int>& r) override;
	void buttonClicked(Button* b) override;

	void newMessage(const ContainerAsyncEvent& e) override;

	void updateFilterButtonStates();
};
