/*
  ==============================================================================

	CommunityModuleInfoEditor.cpp
	Created: 29 Jan 2019 3:53:01pm
	Author:  bkupe

  ==============================================================================
*/

CommunityModuleInfoEditor::CommunityModuleInfoEditor(CommunityModuleInfo * cmi, bool isRoot) :
	GenericControllableContainerEditor(cmi, isRoot, false),
	cmi(cmi),
	statusBadge("statusBadge", ""),
	urlLabel("urlLabel", "URL : " + cmi->url)
{
	statusBadge.setEditable(false);
	statusBadge.setFont(12);
	statusBadge.setJustificationType(Justification::centredRight);
	statusBadge.setColour(statusBadge.textColourId, TEXT_COLOR.withAlpha(0.85f));
	addAndMakeVisible(statusBadge);

	urlLabel.setEditable(false);
	urlLabel.setColour(urlLabel.textColourId, BLUE_COLOR);
	urlLabel.setFont(12);
	urlLabel.setMouseCursor(MouseCursor::PointingHandCursor);
	urlLabel.addMouseListener(this, false);

	versionsLabel.setEditable(false);
	versionsLabel.setColour(versionsLabel.textColourId, TEXT_COLOR);
	versionsLabel.setFont(12);
	versionsLabel.setJustificationType(Justification::centredRight);

	updateVersionUI();
	updateCollapsedChrome();

	// Keep collapsed rows header-sized so the manager doesn't lay out fat empty rows.
	setSize(150, headerHeight);
}

CommunityModuleInfoEditor::~CommunityModuleInfoEditor()
{
}

void CommunityModuleInfoEditor::ensureDetailsBuilt()
{
	if (detailsBuilt) return;
	detailsBuilt = true;

	description = std::make_unique<TextEditor>();
	description->setReadOnly(true);
	description->setMultiLine(true);
	description->setColour(TextEditor::backgroundColourId, Colours::transparentBlack);
	description->setColour(TextEditor::outlineColourId, Colours::transparentBlack);
	description->setColour(TextEditor::shadowColourId, Colours::transparentBlack);
	description->setColour(TextEditor::textColourId, TEXT_COLOR);
	description->setText(cmi->description);

	if (installBT == nullptr)
		installBT.reset(cmi->installTriger->createButtonUI());
	if (uninstallBT == nullptr)
		uninstallBT.reset(cmi->uninstallTrigger->createButtonUI());
}

void CommunityModuleInfoEditor::updateCollapsedChrome()
{
	const bool collapsed = container->editorIsCollapsed;
	const bool showUpdateOnHeader = cmi->status == CommunityModuleInfo::NEW_VERSION_AVAILABLE;

	if (collapsed)
	{
		removeChildComponent(&urlLabel);
		removeChildComponent(&versionsLabel);
		if (description != nullptr) removeChildComponent(description.get());
		if (uninstallBT != nullptr) removeChildComponent(uninstallBT.get());

		if (showUpdateOnHeader)
		{
			if (installBT == nullptr)
				installBT.reset(cmi->installTriger->createButtonUI());
			installBT->customLabel = "Update";
			addAndMakeVisible(installBT.get());
			installBT->repaint();
		}
		else if (installBT != nullptr)
		{
			removeChildComponent(installBT.get());
		}
	}
	else
	{
		ensureDetailsBuilt();

		switch (cmi->status)
		{
		case CommunityModuleInfo::NEW_VERSION_AVAILABLE: installBT->customLabel = "Update"; break;
		case CommunityModuleInfo::NOT_INSTALLED: installBT->customLabel = ""; break;
		default: installBT->customLabel = "Up to date"; break;
		}
		installBT->repaint();

		addAndMakeVisible(installBT.get());
		addAndMakeVisible(uninstallBT.get());
		addAndMakeVisible(description.get());
		addAndMakeVisible(&urlLabel);
		addAndMakeVisible(&versionsLabel);
	}

	statusBadge.setVisible(true);
}

void CommunityModuleInfoEditor::setCollapsed(bool value, bool force, bool animate, bool doNotRebuild)
{
	GenericControllableContainerEditor::setCollapsed(value, force, animate, doNotRebuild);
	updateCollapsedChrome();
}

void CommunityModuleInfoEditor::updateVersionUI()
{
	String s = "Version : " + cmi->onlineVersion;
	String badge;
	Colour badgeColour = TEXT_COLOR.withAlpha(0.7f);

	switch (cmi->status)
	{
	case CommunityModuleInfo::NOT_INSTALLED:
		if (installBT != nullptr) installBT->customLabel = "";
		badge = cmi->onlineVersion;
		break;

	case CommunityModuleInfo::NEW_VERSION_AVAILABLE:
		if (installBT != nullptr) installBT->customLabel = "Update";
		badge = "Update";
		badgeColour = HIGHLIGHT_COLOR;
		s += " (Local : " + cmi->localVersion + ")";
		break;

	case CommunityModuleInfo::UP_TO_DATE:
		if (installBT != nullptr) installBT->customLabel = "Up to date";
		badge = "Installed";
		badgeColour = GREEN_COLOR;
		s += " (Local : " + cmi->localVersion + ")";
		break;

	case CommunityModuleInfo::INSTALLED:
	default:
		if (installBT != nullptr) installBT->customLabel = "Up to date";
		badge = "Installed";
		badgeColour = GREEN_COLOR;
		s += " (Local : " + cmi->localVersion + ")";
		break;
	}

	statusBadge.setColour(statusBadge.textColourId, badgeColour);
	statusBadge.setText(badge, dontSendNotification);
	versionsLabel.setText(s, dontSendNotification);

	updateCollapsedChrome();

	if (installBT != nullptr) installBT->repaint();

	const bool local = cmi->isLocal->boolValue();
	if (cmi->uninstallTrigger->enabled != local)
		cmi->uninstallTrigger->setEnabled(local);

	resized();
}

void CommunityModuleInfoEditor::controllableFeedbackUpdate(Controllable * c)
{
	updateVersionUI();
}

void CommunityModuleInfoEditor::resizedInternalHeader(Rectangle<int>& r)
{
	if (cmi->status == CommunityModuleInfo::NEW_VERSION_AVAILABLE && container->editorIsCollapsed && installBT != nullptr)
	{
		installBT->setBounds(r.removeFromRight(70).reduced(2));
		r.removeFromRight(4);
	}

	statusBadge.setBounds(r.removeFromRight(70).reduced(2));
	r.removeFromRight(4);

	GenericControllableContainerEditor::resizedInternalHeader(r);
}

void CommunityModuleInfoEditor::resizedInternalContent(Rectangle<int>& r)
{
	r.setHeight(120);

	if (uninstallBT != nullptr && installBT != nullptr)
	{
		Rectangle<int> footer = r.removeFromBottom(20).reduced(2);
		uninstallBT->setBounds(footer.removeFromRight(100));
		footer.removeFromRight(8);
		installBT->setBounds(footer.removeFromRight(80));
		footer.removeFromRight(8);
		versionsLabel.setBounds(footer);

		r.removeFromBottom(8);
	}

	urlLabel.setBounds(r.removeFromBottom(20));
	r.removeFromBottom(8);
	if (description != nullptr)
		description->setBounds(r);

	r.translate(0, 120);
}

void CommunityModuleInfoEditor::mouseDown(const MouseEvent & e)
{
	if (e.eventComponent == &urlLabel)
	{
		URL(cmi->url).launchInDefaultBrowser();
	}

	GenericControllableContainerEditor::mouseDown(e);
}
