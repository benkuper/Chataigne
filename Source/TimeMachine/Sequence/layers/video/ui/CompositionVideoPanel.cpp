/*
  ==============================================================================

    CompositionVideoPanel.cpp
    Created: 27 Sep 2026

    Operator viewer for exclusive video destinations. The combo picks which
    Video monitor out / NDI Output route to mirror; it is not itself a destination.

  ==============================================================================
*/

#include "TimeMachine/TimeMachineIncludes.h"
#include "CompositionVideoPanel.h"
#include "Module/modules/video/NDIOutModule.h"
#include "Module/modules/video/VideoMonitorOutModule.h"

namespace
{
	int countVideoDestinations()
	{
		int count = 0;
		if (ModuleManager::getInstanceWithoutCreating() == nullptr) return 0;
		for (auto* module : ModuleManager::getInstance()->items)
		{
			if (dynamic_cast<VideoMonitorOutModule*>(module) != nullptr) ++count;
			else if (auto* ndi = dynamic_cast<NDIOutModule*>(module))
				count += ndi->outputs.items.size();
		}
		return count;
	}
}

CompositionVideoPanel::CompositionVideoPanel(const String& contentName) :
	ShapeShifterContentComponent(contentName)
{
	outputChooser.setTextWhenNothingSelected("No video output");
	outputChooser.setTextWhenNoChoicesAvailable("No video output");
	outputChooser.addListener(this);
	addAndMakeVisible(outputChooser);

	surface = new CompositionRenderer::CompositionSurface(VideoGLContext::getInstance());
	addAndMakeVisible(surface);
	surface->setWantsKeyboardFocus(false);
	surface->setInterceptsMouseClicks(false, false);
	surface->settings.blackBackground = true;
	surface->lockOutputFilter = true;
	surface->outputFilter = 0;

	if (ModuleManager::getInstanceWithoutCreating() != nullptr)
		ModuleManager::getInstance()->addAsyncManagerListener(this);

	rebuildOutputChooser();

	// visibilityChanged() is not always called at construction; surface needs the
	// holder GL context before showGL attaches.
	startTimerHz(10);
}

CompositionVideoPanel::~CompositionVideoPanel()
{
	stopTimer();
	outputChooser.removeListener(this);

	if (ModuleManager::getInstanceWithoutCreating() != nullptr)
		ModuleManager::getInstance()->removeAsyncManagerListener(this);

	if (surface != nullptr)
	{
		surface->hideGL();
		delete surface;
		surface = nullptr;
	}
}

void CompositionVideoPanel::paint(juce::Graphics& g)
{
	g.fillAll(Colours::black);
}

void CompositionVideoPanel::resized()
{
	auto r = getLocalBounds();
	outputChooser.setBounds(r.removeFromTop(24).reduced(4, 2));
	if (surface != nullptr)
		surface->setBounds(r);
}

void CompositionVideoPanel::visibilityChanged()
{
	updateGLVisibility();
}

void CompositionVideoPanel::timerCallback()
{
	updateGLVisibility();
	syncSelectedOutputLook();
	// NDI Output items can appear without a ModuleManager event.
	if (++rebuildTicks >= 10)
	{
		rebuildTicks = 0;
		if (countVideoDestinations() != lastDestinationCount)
			rebuildOutputChooser();
	}
}

void CompositionVideoPanel::updateGLVisibility()
{
	if (surface == nullptr) return;
	if (isVisible()) surface->showGL();
	else surface->hideGL();
}

void CompositionVideoPanel::comboBoxChanged(ComboBox* box)
{
	if (box == &outputChooser)
		applySelectedOutputFilter();
}

void CompositionVideoPanel::newMessage(const ModuleManager::ManagerEvent&)
{
	rebuildOutputChooser();
}

void CompositionVideoPanel::rebuildOutputChooser()
{
	const int selectedId = outputChooser.getSelectedId();
	const uint64_t previous = (selectedId > 0 && selectedId <= chooserRouteIds.size())
		? chooserRouteIds[selectedId - 1] : 0;

	outputChooser.clear(dontSendNotification);
	chooserRouteIds.clear();
	lastDestinationCount = 0;

	chooserRouteIds.add(0);
	outputChooser.addItem("None", 1);

	int nextId = 2;
	if (ModuleManager::getInstanceWithoutCreating() != nullptr)
	{
		for (auto* module : ModuleManager::getInstance()->items)
		{
			if (auto* monitor = dynamic_cast<VideoMonitorOutModule*>(module))
			{
				chooserRouteIds.add(monitor->routeId);
				outputChooser.addItem("Monitor: " + monitor->niceName, nextId++);
				++lastDestinationCount;
			}
			else if (auto* ndi = dynamic_cast<NDIOutModule*>(module))
			{
				for (auto* output : ndi->outputs.items)
				{
					if (output == nullptr) continue;
					chooserRouteIds.add(output->routeId);
					outputChooser.addItem("NDI: " + output->niceName, nextId++);
					++lastDestinationCount;
				}
			}
		}
	}

	int selectId = 1;
	if (previous != 0)
	{
		for (int i = 0; i < chooserRouteIds.size(); ++i)
		{
			if (chooserRouteIds[i] == previous)
			{
				selectId = i + 1;
				break;
			}
		}
	}
	else if (chooserRouteIds.size() > 1)
	{
		selectId = 2; // first real destination
	}

	outputChooser.setSelectedId(selectId, dontSendNotification);
	applySelectedOutputFilter();
}

void CompositionVideoPanel::applySelectedOutputFilter()
{
	if (surface == nullptr) return;
	const int id = outputChooser.getSelectedId();
	surface->outputFilter = (id > 0 && id <= chooserRouteIds.size())
		? chooserRouteIds[id - 1] : 0;
	syncSelectedOutputLook();
}

void CompositionVideoPanel::syncSelectedOutputLook()
{
	if (surface == nullptr) return;

	VideoMonitorOutModule* monitor = nullptr;
	const uint64_t route = surface->outputFilter;
	if (route != 0 && ModuleManager::getInstanceWithoutCreating() != nullptr)
	{
		for (auto* module : ModuleManager::getInstance()->items)
		{
			if (auto* m = dynamic_cast<VideoMonitorOutModule*>(module))
			{
				if (m->routeId == route)
				{
					monitor = m;
					break;
				}
			}
		}
	}

	if (monitor != nullptr)
	{
		monitor->applyOutputLookTo(surface->settings);
		return;
	}

	// NDI / None: show the flat composite without monitor-out warp.
	auto& s = surface->settings;
	s.cornerCorrection = false;
	s.meshWarp = false;
	s.meshPointsValid = false;
	s.resetCorners();
	s.featherEnabled = false;
	s.testCard = false;
}
