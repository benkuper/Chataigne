/*
  ==============================================================================

    CompositionVideoPanel.h
    Created: 27 Sep 2026

    Dockable/floating organicui window that views one exclusive video destination
    (Video monitor out or NDI Output) via a CompositionSurface filter.

  ==============================================================================
*/

#pragma once

#include "CompositionRenderer.h"
#include "Module/ModuleIncludes.h"

class CompositionVideoPanel :
	public ShapeShifterContentComponent,
	public ComboBox::Listener,
	public ModuleManager::AsyncListener,
	private juce::Timer
{
public:
	CompositionVideoPanel(const String& contentName);
	~CompositionVideoPanel();

	static ShapeShifterContent* create(const String& contentName) { return new CompositionVideoPanel(contentName); }

	CompositionRenderer::CompositionSurface* surface = nullptr;
	ComboBox outputChooser;

	void paint(juce::Graphics& g) override;
	void resized() override;
	void visibilityChanged() override;
	void timerCallback() override;
	void comboBoxChanged(ComboBox* box) override;
	void newMessage(const ModuleManager::ManagerEvent& e) override;

private:
	void updateGLVisibility();
	void rebuildOutputChooser();
	void applySelectedOutputFilter();
	void syncSelectedOutputLook();

	// Parallel to combo ids (1-based): chooserRouteIds[id - 1].
	Array<uint64_t> chooserRouteIds;
	int lastDestinationCount = -1;
	int rebuildTicks = 0;

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CompositionVideoPanel)
};
