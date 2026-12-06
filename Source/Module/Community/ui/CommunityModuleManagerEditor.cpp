/*
  ==============================================================================

	CommunityModuleManagerEditor.cpp
	Created: 6 Dec 2026
	Author:  bkupe

  ==============================================================================
*/

CommunityModuleManagerEditor::CommunityModuleManagerEditor(CommunityModuleManager* manager, bool isRoot) :
	GenericManagerEditor(manager, isRoot),
	cManager(manager),
	allBT("All"),
	installedBT("Installed"),
	availableBT("Available")
{
	headerHeight = 28;

	allBT.setClickingTogglesState(true);
	installedBT.setClickingTogglesState(true);
	availableBT.setClickingTogglesState(true);
	allBT.setRadioGroupId(1);
	installedBT.setRadioGroupId(1);
	availableBT.setRadioGroupId(1);
	allBT.setToggleState(true, dontSendNotification);

	allBT.addListener(this);
	installedBT.addListener(this);
	availableBT.addListener(this);

	addAndMakeVisible(allBT);
	addAndMakeVisible(installedBT);
	addAndMakeVisible(availableBT);

	const bool hasCatalog = cManager != nullptr && cManager->items.size() > 0;

	if (!hasCatalog && cManager != nullptr && cManager->isThreadRunning())
	{
		waitingForFetch = true;
		clear();
		itemEditors.clear();
		updateItemCount = 0;
		startTimer(100);
		resized();
	}
	else
	{
		waitingForFetch = false;
		resetAndBuild();
	}
}

CommunityModuleManagerEditor::~CommunityModuleManagerEditor()
{
	stopTimer();
}

void CommunityModuleManagerEditor::setCatalogFilter(CatalogFilter f)
{
	if (catalogFilter == f) return;
	catalogFilter = f;
	updateFilterButtonStates();
	requestRebuild(true);
}

bool CommunityModuleManagerEditor::isUpdateCandidate(CommunityModuleInfo* info) const
{
	return info != nullptr
		&& info->isLocal->boolValue()
		&& info->status == CommunityModuleInfo::NEW_VERSION_AVAILABLE;
}

bool CommunityModuleManagerEditor::matchesCatalogFilter(CommunityModuleInfo* info) const
{
	if (info == nullptr) return false;

	switch (catalogFilter)
	{
	case INSTALLED:
		return info->status == CommunityModuleInfo::UP_TO_DATE
			|| info->status == CommunityModuleInfo::INSTALLED;
	case AVAILABLE:
		return info->status == CommunityModuleInfo::NOT_INSTALLED;
	case ALL:
	default:
		return true;
	}
}

void CommunityModuleManagerEditor::updateFilterButtonStates()
{
	allBT.setToggleState(catalogFilter == ALL, dontSendNotification);
	installedBT.setToggleState(catalogFilter == INSTALLED, dontSendNotification);
	availableBT.setToggleState(catalogFilter == AVAILABLE, dontSendNotification);
}

void CommunityModuleManagerEditor::requestRebuild(bool immediate)
{
	if (isRebuilding || inspectable.wasObjectDeleted()) return;

	const bool emptyCatalog = cManager == nullptr || cManager->items.isEmpty();
	if (emptyCatalog && cManager != nullptr && cManager->isThreadRunning())
	{
		waitingForFetch = true;
		if (!isTimerRunning()) startTimer(100);
		repaint();
		return;
	}

	if (immediate)
	{
		stopTimer();
		waitingForFetch = false;
		resetAndBuild();
		return;
	}

	startTimer(100);
}

void CommunityModuleManagerEditor::timerCallback()
{
	if (inspectable.wasObjectDeleted())
	{
		stopTimer();
		return;
	}

	const bool emptyCatalog = cManager == nullptr || cManager->items.isEmpty();
	if (emptyCatalog && cManager != nullptr && cManager->isThreadRunning())
	{
		waitingForFetch = true;
		repaint();
		return;
	}

	stopTimer();
	waitingForFetch = false;
	resetAndBuild();
}

void CommunityModuleManagerEditor::resetAndBuild()
{
	stopTimer();
	isRebuilding = true;
	waitingForFetch = false;

	clear();
	itemEditors.clear();
	updateItemCount = 0;
	updatesHeaderBounds = {};
	catalogHeaderBounds = {};

	if (cManager == nullptr)
	{
		isRebuilding = false;
		return;
	}

	if (cManager->items.isEmpty() && cManager->isThreadRunning())
	{
		waitingForFetch = true;
		isRebuilding = false;
		startTimer(100);
		resized();
		return;
	}

	Array<CommunityModuleInfo*> updates;
	Array<CommunityModuleInfo*> catalog;

	for (auto& i : cManager->items)
	{
		if (i == nullptr) continue;

		i->updateLocalData(true);

		if (isUpdateCandidate(i))
			updates.add(i);
		else if (matchesCatalogFilter(i))
			catalog.add(i);
	}

	updateItemCount = updates.size();

	for (auto& i : updates)
		addEditorUI(i);

	for (auto& i : catalog)
		addEditorUI(i);

	isRebuilding = false;
	resized();
	containerEditorListeners.call(&ContainerEditorListener::containerRebuilt, this);
}

InspectableEditor* CommunityModuleManagerEditor::addEditorUI(ControllableContainer* cc, bool resize)
{
	// Append in the order we request. Base impl inserts by fetch/container order.
	if (cc == nullptr) return nullptr;

	InspectableEditor* ui = getEditorUIForContainer(cc);
	childEditors.add(ui);
	addAndMakeVisible(ui);

	if (BaseItemEditor* bui = dynamic_cast<BaseItemEditor*>(ui))
		itemEditors.addIfNotAlreadyThere(bui);

	if (resize) resized();
	return ui;
}

void CommunityModuleManagerEditor::paint(Graphics& g)
{
	GenericManagerEditor::paint(g);

	if (waitingForFetch || (cManager != nullptr && cManager->items.isEmpty() && cManager->isThreadRunning()))
	{
		g.setColour(TEXT_COLOR.withAlpha(0.7f));
		g.setFont(14.0f);
		g.drawFittedText("Loading community modules...", getContentBounds().reduced(12), Justification::centred, 2);
		return;
	}

	g.setFont(12.0f);
	g.setColour(TEXT_COLOR.withAlpha(0.7f));

	if (!updatesHeaderBounds.isEmpty())
		g.drawText("Updates (" + String(updateItemCount) + ")", updatesHeaderBounds, Justification::centredLeft, false);

	if (!catalogHeaderBounds.isEmpty())
		g.drawText("Catalog", catalogHeaderBounds, Justification::centredLeft, false);
}

void CommunityModuleManagerEditor::resizedInternalHeader(Rectangle<int>& r)
{
	const int chipW = 72;
	availableBT.setBounds(r.removeFromRight(chipW).reduced(2));
	installedBT.setBounds(r.removeFromRight(chipW).reduced(2));
	allBT.setBounds(r.removeFromRight(jmin(chipW, 48)).reduced(2));
	r.removeFromRight(4);

	GenericManagerEditor::resizedInternalHeader(r);
}

void CommunityModuleManagerEditor::resizedInternalContent(Rectangle<int>& r)
{
	const int sectionH = 18;
	updatesHeaderBounds = {};
	catalogHeaderBounds = {};

	if (waitingForFetch || childEditors.isEmpty())
	{
		r.translate(0, 40);
		return;
	}

	if (updateItemCount > 0)
	{
		updatesHeaderBounds = r.removeFromTop(sectionH);
		r.removeFromTop(2);
	}

	int index = 0;
	for (auto& cui : childEditors)
	{
		if (cui == nullptr || cui->inspectable.wasObjectDeleted()) return;
		if (cui->isVisible() == cui->inspectable->hideInEditor) cui->setVisible(!cui->inspectable->hideInEditor);
		if (cui->inspectable->hideInEditor) continue;

		if (index == updateItemCount && updateItemCount > 0)
		{
			catalogHeaderBounds = r.removeFromTop(sectionH);
			r.removeFromTop(2);
		}

		int th = cui->getHeight();
		cui->setBounds(r.withHeight(th));
		r.translate(0, th + 4);
		++index;
	}
}

void CommunityModuleManagerEditor::buttonClicked(Button* b)
{
	if (b == &allBT) setCatalogFilter(ALL);
	else if (b == &installedBT) setCatalogFilter(INSTALLED);
	else if (b == &availableBT) setCatalogFilter(AVAILABLE);
	else GenericManagerEditor::buttonClicked(b);
}

void CommunityModuleManagerEditor::newMessage(const ContainerAsyncEvent& e)
{
	switch (e.type)
	{
	case ContainerAsyncEvent::ControllableContainerAdded:
	case ContainerAsyncEvent::ControllableContainerRemoved:
	case ContainerAsyncEvent::ControllableAdded:
		// Catalog is replaced in bulk; ignore per-item churn until NeedsRebuild.
		return;

	case ContainerAsyncEvent::ControllableContainerNeedsRebuild:
	case ContainerAsyncEvent::ControllableContainerReordered:
		requestRebuild(true);
		return;

	case ContainerAsyncEvent::ControllableFeedbackUpdate:
		if (e.targetControllable != nullptr)
		{
			if (CommunityModuleInfo* info = dynamic_cast<CommunityModuleInfo*>(e.targetControllable->parentContainer.get()))
			{
				if (e.targetControllable == info->isLocal)
					requestRebuild(true);
				return;
			}
		}
		break;

	default:
		break;
	}

	GenericControllableContainerEditor::newMessage(e);
}
