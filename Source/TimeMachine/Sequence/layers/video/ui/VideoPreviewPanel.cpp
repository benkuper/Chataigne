/*
  ==============================================================================

    VideoPreviewPanel.cpp
    Created: 27 Sep 2026

    Shows the video of the current VideoLayer in its own dockable/floating
    organicui window. The engine is owned by the layer and rendered on the
    shared holder context ; this panel composites it through a
    CompositionSurface filtered to the current layer.

  ==============================================================================
*/

#include "TimeMachine/TimeMachineIncludes.h"
#include "VideoPreviewPanel.h"
#include "Module/modules/video/VideoInputModule.h"

VideoPreviewPanel::VideoPreviewPanel(const String& contentName) :
	ShapeShifterContentComponent(contentName)
{
	surface = CompositionRenderer::CompositionSurface::create(VideoGLContext::getInstance());
	addAndMakeVisible(*surface);
	surface->setWantsKeyboardFocus(false);
	surface->setInterceptsMouseClicks(false, false);

	startTimerHz(30);
	updateCurrentVideoLayer();
}

VideoPreviewPanel::~VideoPreviewPanel()
{
	stopTimer();

	if (surface != nullptr)
	{
		surface->layerFilter = nullptr;
		surface->sequenceFilter = nullptr;
		surface->hideGL();
		removeChildComponent(surface.get());
		surface.reset();
	}
}

VideoLayer* VideoPreviewPanel::getCurrentVideoLayer()
{
	if (InspectableSelectionManager::mainSelectionManager != nullptr)
	{
		for (auto& wi : InspectableSelectionManager::mainSelectionManager->currentInspectables)
		{
			if (wi.wasObjectDeleted() || wi == nullptr) continue;

			if (ControllableContainer* cc = dynamic_cast<ControllableContainer*>(wi.get()))
			{
				ControllableContainer* c = cc;
				while (c != nullptr)
				{
					if (VideoLayer* vl = dynamic_cast<VideoLayer*>(c)) return vl;
					c = c->parentContainer.get();
				}
			}
		}
	}

	if (ChataigneSequenceManager::getInstanceWithoutCreating() != nullptr)
	{
		for (auto& seq : ChataigneSequenceManager::getInstance()->items)
		{
			for (auto& layer : seq->layerManager->items)
			{
				if (layer == nullptr) continue;
				if (VideoLayer* vl = dynamic_cast<VideoLayer*>(layer)) return vl;
			}
		}
	}

	return nullptr;
}

VideoInputModule* VideoPreviewPanel::getSelectedInputModule()
{
	if (InspectableSelectionManager::mainSelectionManager == nullptr) return nullptr;

	for (auto& wi : InspectableSelectionManager::mainSelectionManager->currentInspectables)
	{
		if (wi.wasObjectDeleted() || wi == nullptr) continue;
		ControllableContainer* c = dynamic_cast<ControllableContainer*>(wi.get());
		while (c != nullptr)
		{
			if (VideoInputModule* in = dynamic_cast<VideoInputModule*>(c)) return in;
			c = c->parentContainer.get();
		}
	}
	return nullptr;
}

void VideoPreviewPanel::updateCurrentVideoLayer()
{
	if (currentLayer.wasObjectDeleted()) currentLayer = nullptr;
	if (currentInput.wasObjectDeleted()) currentInput = nullptr;

	//A selected video input module takes over the preview with its live frame
	if (VideoInputModule* in = getSelectedInputModule())
	{
		if (surface != nullptr)
		{
			surface->hideGL();
			surface->setVisible(false);
		}
		currentInput = in;
		repaint();
		return;
	}

	if (currentInput != nullptr)
	{
		currentInput = nullptr;
		if (surface != nullptr) surface->setVisible(true);
		currentLayer = nullptr;
	}

	VideoLayer* layer = getCurrentVideoLayer();

	if (layer == currentLayer.get())
	{
		if (surface != nullptr) surface->setBounds(getLocalBounds());
		return;
	}

	currentLayer = layer;

	if (surface != nullptr)
	{
		surface->layerFilter = layer;
		surface->sequenceFilter = layer != nullptr ? layer->sequence : nullptr;
	}

	repaint();
}

void VideoPreviewPanel::paint(juce::Graphics& g)
{
	g.fillAll(juce::Colour::greyLevel(0.08f));

	if (currentInput.wasObjectDeleted()) return;
	if (auto* in = dynamic_cast<VideoInputModule*>((ControllableContainer*) currentInput.get()))
	{
		juce::Image img = in->getLatestImage();
		if (img.isValid())
		{
			g.drawImageWithin(img, 0, 0, getWidth(), getHeight(), juce::RectanglePlacement::centred | juce::RectanglePlacement::xMid | juce::RectanglePlacement::yMid);
		}
		else
		{
			g.setColour(juce::Colours::white.withAlpha(0.5f));
			g.drawText(in->niceName + "\n" + in->status->stringValue(), getLocalBounds(), juce::Justification::centred);
		}
	}
}

void VideoPreviewPanel::resized()
{
	if (surface != nullptr)
		surface->setBounds(getLocalBounds());
}

void VideoPreviewPanel::visibilityChanged()
{
	if (isShowing()) updateCurrentVideoLayer();
	updateGLVisibility();
}

void VideoPreviewPanel::updateGLVisibility()
{
	if (surface == nullptr) return;

	auto* layer = dynamic_cast<VideoLayer*>(currentLayer.get());
	if (isShowing() && layer != nullptr && !layer->clipManager.items.isEmpty())
		surface->showGL();
	else
		surface->hideGL();
}

void VideoPreviewPanel::timerCallback()
{
	// Detect the active video layer (selection based, falling back to the first
	// video layer) and retarget the surface filter if it changed.
	if (isShowing()) updateCurrentVideoLayer();
	updateGLVisibility();
}
