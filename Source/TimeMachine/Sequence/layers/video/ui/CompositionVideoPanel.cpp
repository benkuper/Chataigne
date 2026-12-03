/*
  ==============================================================================

    CompositionVideoPanel.cpp
    Created: 27 Sep 2026

    Operator viewer for exclusive video destinations. The combo picks which
    Video monitor out / NDI Output / OMT out route to mirror; it is not itself
    a destination.

  ==============================================================================
*/

#include "TimeMachine/TimeMachineIncludes.h"
#include "CompositionVideoPanel.h"
#include "Module/modules/video/NDIOutModule.h"
#include "Module/modules/video/OMTOutModule.h"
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
			else if (dynamic_cast<OMTOutModule*>(module) != nullptr) ++count;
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
	layoutSurfaceToOutputAspect();
}

void CompositionVideoPanel::visibilityChanged()
{
	updateGLVisibility();
}

void CompositionVideoPanel::timerCallback()
{
	updateGLVisibility();
	syncSelectedOutputLook();
	layoutSurfaceToOutputAspect();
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
			else if (auto* omt = dynamic_cast<OMTOutModule*>(module))
			{
				chooserRouteIds.add(omt->routeId);
				outputChooser.addItem("OMT: " + omt->niceName, nextId++);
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
	layoutSurfaceToOutputAspect();
}

bool CompositionVideoPanel::resolveSelectedOutputSize(int& width, int& height) const
{
	width = 0;
	height = 0;
	if (surface == nullptr) return false;

	const uint64_t route = surface->outputFilter;
	if (route == 0 || ModuleManager::getInstanceWithoutCreating() == nullptr)
		return false;

	for (auto* module : ModuleManager::getInstance()->items)
	{
		if (auto* monitor = dynamic_cast<VideoMonitorOutModule*>(module))
		{
			if (monitor->routeId != route) continue;
			return monitor->getOutputSize(width, height);
		}

		if (auto* omt = dynamic_cast<OMTOutModule*>(module))
		{
			if (omt->routeId != route) continue;
			if (omt->width == nullptr || omt->height == nullptr) return false;
			width = jmax(1, omt->width->intValue());
			height = jmax(1, omt->height->intValue());
			return true;
		}

		if (auto* ndi = dynamic_cast<NDIOutModule*>(module))
		{
			for (auto* output : ndi->outputs.items)
			{
				if (output == nullptr || output->routeId != route) continue;
				if (output->width == nullptr || output->height == nullptr) return false;
				width = jmax(1, output->width->intValue());
				height = jmax(1, output->height->intValue());
				return true;
			}
		}
	}

	return false;
}

void CompositionVideoPanel::layoutSurfaceToOutputAspect()
{
	if (surface == nullptr) return;

	auto area = getLocalBounds();
	area.removeFromTop(24);
	if (area.isEmpty())
	{
		surface->setBounds(area);
		return;
	}

	int outW = 0, outH = 0;
	if (! resolveSelectedOutputSize(outW, outH) || outW <= 0 || outH <= 0)
	{
		previewOutputWidth = 0;
		previewOutputHeight = 0;
		surface->setBounds(area);
		return;
	}

	previewOutputWidth = outW;
	previewOutputHeight = outH;

	const double outAspect = (double) outW / (double) outH;
	const double areaAspect = (double) area.getWidth() / (double) jmax(1, area.getHeight());
	Rectangle<int> fitted = area;
	if (areaAspect > outAspect)
	{
		const int w = jmax(1, roundToInt((double) area.getHeight() * outAspect));
		fitted = area.withSizeKeepingCentre(w, area.getHeight());
	}
	else
	{
		const int h = jmax(1, roundToInt((double) area.getWidth() / outAspect));
		fitted = area.withSizeKeepingCentre(area.getWidth(), h);
	}

	surface->setBounds(fitted);
}

void CompositionVideoPanel::syncSelectedOutputLook()
{
	if (surface == nullptr) return;

	auto& s = surface->settings;
	const uint64_t route = surface->outputFilter;
	int outW = 0, outH = 0;
	const bool haveSize = resolveSelectedOutputSize(outW, outH);

	if (route != 0 && ModuleManager::getInstanceWithoutCreating() != nullptr)
	{
		for (auto* module : ModuleManager::getInstance()->items)
		{
			if (auto* monitor = dynamic_cast<VideoMonitorOutModule*>(module))
			{
				if (monitor->routeId == route)
				{
					monitor->applyOutputLookTo(s);
					s.testCardMonitorWidth = haveSize ? outW : 0;
					s.testCardMonitorHeight = haveSize ? outH : 0;
					s.blackBackground = true;
					return;
				}
			}

			if (auto* omt = dynamic_cast<OMTOutModule*>(module))
			{
				if (omt->routeId != route) continue;
				s.cornerCorrection = false;
				s.meshWarp = false;
				s.meshPointsValid = false;
				s.resetCorners();
				s.featherEnabled = false;
				s.testCard = omt->testCard != nullptr && omt->testCard->boolValue();
				s.testCardMonitorWidth = haveSize ? outW : 0;
				s.testCardMonitorHeight = haveSize ? outH : 0;
				s.blackBackground = true;
				return;
			}

			if (auto* ndi = dynamic_cast<NDIOutModule*>(module))
			{
				for (auto* output : ndi->outputs.items)
				{
					if (output == nullptr || output->routeId != route) continue;
					s.cornerCorrection = false;
					s.meshWarp = false;
					s.meshPointsValid = false;
					s.resetCorners();
					s.featherEnabled = false;
					s.testCard = output->testCard != nullptr && output->testCard->boolValue();
					s.testCardMonitorWidth = haveSize ? outW : 0;
					s.testCardMonitorHeight = haveSize ? outH : 0;
					s.blackBackground = true;
					return;
				}
			}
		}
	}

	// None / unknown: flat composite, no overlay.
	s.cornerCorrection = false;
	s.meshWarp = false;
	s.meshPointsValid = false;
	s.resetCorners();
	s.featherEnabled = false;
	s.testCard = false;
	s.testCardMonitorWidth = 0;
	s.testCardMonitorHeight = 0;
}
