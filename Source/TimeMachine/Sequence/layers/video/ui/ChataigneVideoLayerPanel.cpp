/*
  ==============================================================================

    ChataigneVideoLayerPanel.cpp
    Created: 26 Sep 2026

  ==============================================================================
*/

#include "ChataigneVideoLayerPanel.h"

ChataigneVideoLayerPanel::ChataigneVideoLayerPanel(ChataigneVideoLayer* layer) :
	VideoLayerPanel(layer),
	chataigneVideoLayer(layer)
{
	alphaUI.reset(chataigneVideoLayer->alpha->createSlider());
	addAndMakeVisible(alphaUI.get());
	contentComponents.add(alphaUI.get());

	moduleChooser.setTextWhenNoChoicesAvailable("No audio module");
	moduleChooser.setTextWhenNothingSelected("Audio output");
	moduleChooser.allowNone = true;
	moduleChooser.filterModuleFunc = &ChataigneVideoLayerPanel::isAudioModule;
	moduleChooser.buildModuleBox();
	moduleChooser.addChooserListener(this);
	moduleChooser.setModuleSelected(chataigneVideoLayer->audioModule, true);
	addAndMakeVisible(moduleChooser);
	contentComponents.add(&moduleChooser);

	videoOutputLabel.setText("Video", dontSendNotification);
	videoOutputLabel.setJustificationType(Justification::centredRight);
	videoOutputLabel.setInterceptsMouseClicks(false, false);
	addAndMakeVisible(videoOutputLabel);
	contentComponents.add(&videoOutputLabel);

	videoOutputUI.reset(chataigneVideoLayer->videoOutput->createTargetUI());
	addAndMakeVisible(videoOutputUI.get());
	contentComponents.add(videoOutputUI.get());

	chataigneVideoLayer->addVideoLayerListener(this);
}

ChataigneVideoLayerPanel::~ChataigneVideoLayerPanel()
{
	if (!inspectable.wasObjectDeleted())
		chataigneVideoLayer->removeVideoLayerListener(this);
}

void ChataigneVideoLayerPanel::resizedInternalHeader(Rectangle<int>& r)
{
	VideoLayerPanel::resizedInternalHeader(r);
}

void ChataigneVideoLayerPanel::resizedInternalContent(Rectangle<int>& r)
{
	VideoLayerPanel::resizedInternalContent(r);

	if (!item->miniMode->boolValue())
	{
		alphaUI->setBounds(r.removeFromTop(16).reduced(2));
		moduleChooser.setBounds(r.removeFromTop(18).reduced(2));
		Rectangle<int> selector = r.removeFromTop(22);
		videoOutputLabel.setBounds(selector.removeFromLeft(42));
		videoOutputUI->setBounds(selector.reduced(2));
	}
}

void ChataigneVideoLayerPanel::targetAudioModuleChanged(ChataigneVideoLayer*)
{
	moduleChooser.setModuleSelected(chataigneVideoLayer->audioModule, true);
}

void ChataigneVideoLayerPanel::selectedModuleChanged(ModuleChooserUI*, Module* m)
{
	chataigneVideoLayer->setAudioModule(dynamic_cast<AudioModule*>(m));
}

void ChataigneVideoLayerPanel::moduleListChanged(ModuleChooserUI*)
{
	moduleChooser.setModuleSelected(chataigneVideoLayer->audioModule, true);
}
