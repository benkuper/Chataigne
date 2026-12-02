/*
  ==============================================================================

    ChataigneVideoLayerPanel.h
    Created: 26 Sep 2026

  ==============================================================================
*/

#pragma once

#include "../ChataigneVideoLayer.h"
#include "Module/ui/ModuleChooserUI.h"

class ChataigneVideoLayerPanel :
	public VideoLayerPanel,
	public ModuleChooserUI::ChooserListener,
	public ChataigneVideoLayerListener
{
public:
	ChataigneVideoLayerPanel(ChataigneVideoLayer* layer);
	~ChataigneVideoLayerPanel();

	ChataigneVideoLayer* chataigneVideoLayer;
	std::unique_ptr<FloatSliderUI> alphaUI;
	ModuleChooserUI moduleChooser { false };
	Label videoOutputLabel;
	std::unique_ptr<TargetParameterUI> videoOutputUI;

	void resizedInternalHeader(Rectangle<int>& r) override;
	void resizedInternalContent(Rectangle<int>& r) override;

	void targetAudioModuleChanged(ChataigneVideoLayer*) override;
	void selectedModuleChanged(ModuleChooserUI*, Module*) override;
	void moduleListChanged(ModuleChooserUI*) override;

	static bool isAudioModule(Module* m) { return dynamic_cast<AudioModule*>(m) != nullptr; }

	JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ChataigneVideoLayerPanel)
};
