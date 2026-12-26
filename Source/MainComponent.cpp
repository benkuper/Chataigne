/*
  ==============================================================================

	This file was auto-generated!

  ==============================================================================
*/

#include "MainIncludes.h"
#include "Module/ModuleIncludes.h"
#include "TimeMachine/TimeMachineIncludes.h"
#if ORGANICUI_USE_MCP
#include "MCP/ChataigneMcp.h"
#endif

using namespace std::placeholders;

String getAppVersion();

namespace
{
class ChataigneSequenceTransportUI final : public SequenceTransportUI
{
public:
	explicit ChataigneSequenceTransportUI(ChataigneSequence* sequence)
		: SequenceTransportUI(sequence)
	{
		Image recordImage(Image::ARGB, 32, 32, true);
		Graphics g(recordImage);
		g.setColour(Colours::red);
		g.fillEllipse(2.0f, 2.0f, 28.0f, 28.0f);
		recordUI.reset(sequence->recordMode->createToggle(recordImage));
		recordUI->setRepaintsOnMouseActivity(true);
		addAndMakeVisible(recordUI.get());
	}

	void resized() override
	{
		SequenceTransportUI::resized();
		Rectangle<int> tools = getLocalBounds().reduced(2).removeFromBottom(24);
		tools.removeFromLeft(loopUI->getRight() + 2 - tools.getX());
		recordUI->setBounds(tools.removeFromLeft(30).withSizeKeepingCentre(16, 16));
		followUI->setBounds(tools.removeFromLeft(30).reduced(4));
		snapUI->setBounds(tools.removeFromLeft(30).reduced(4));
	}

private:
	std::unique_ptr<BoolToggleUI> recordUI;
};

class ChataigneTimeMachineView final : public TimeMachineView
{
public:
	explicit ChataigneTimeMachineView(const String& name) : TimeMachineView(name)
	{
		// The base constructor may have created an editor before virtual dispatch
		// can select the Chataigne transport. Recreate it once construction ends.
		if (editor != nullptr)
		{
			Sequence* selected = editor->sequence;
			setSequence(nullptr);
			setSequence(selected);
		}
	}

	SequenceEditorView* createEditorForSequence(Sequence* sequence) override
	{
		if (auto* chataigne = dynamic_cast<ChataigneSequence*>(sequence))
			return new SequenceEditorView(sequence, nullptr, new ChataigneSequenceTransportUI(chataigne));
		return TimeMachineView::createEditorForSequence(sequence);
	}

	static TimeMachineView* create(const String& name) { return new ChataigneTimeMachineView(name); }
};
}

//==============================================================================
MainContentComponent::MainContentComponent()
{
}


MainContentComponent::~MainContentComponent()
{
}

void MainContentComponent::init()
{
	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("Module Router", &ModuleRouterPanelView::create));
#if ORGANICUI_USE_MCP
    ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("MCP Connections", [](const String& name) -> ShapeShifterContent*
    {
        auto* engine = dynamic_cast<ChataigneEngine*>(Engine::mainEngine);
        if (!engine || !engine->mcp || !engine->mcp->permissions || !engine->mcp->server) return nullptr;
        auto* mcp = engine->mcp.get();
        return new organic::mcp::ConnectionPanel(name, *mcp->connectionSettings, *mcp->enabled, *mcp->port);
    }));
#endif
	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("Modules", &ModuleManagerUI::create));
#if ORGANICUI_USE_ASSISTANT
    ShapeShifterFactory::getInstance()->aliases.set("ChatGPT Assistant", "AI Assistant");
    ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("AI Assistant", [](const String& name) -> ShapeShifterContent*
    {
        auto* engine = dynamic_cast<ChataigneEngine*>(Engine::mainEngine);
        if (!engine || !engine->mcp || !engine->mcp->assistantHub) return nullptr;
        return new organic::assistant::HubPanel(name, *engine->mcp->assistantHub);
    }));
#endif

	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("Custom Variables", &CVGroupManagerUI::create));
	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("Morpher", &MorpherPanel::create));

	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("Sequences", &createSequenceManagerUI));
	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("Sequence Editor", &ChataigneTimeMachineView::create));

	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("States", &StateManagerUI::create));
	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("State Machine", &StateMachineView::create));

	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("Command Templates", &CommandTemplateManagerPanel::create));

	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("Preview Video", &VideoPreviewPanel::create));
	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("Composition Video", &CompositionVideoPanel::create));
	ShapeShifterFactory::getInstance()->defs.add(new ShapeShifterDefinition("Visualizer", &VisualizerView::create));

	OrganicMainContentComponent::init();

	String lastVersion = getAppProperties().getUserSettings()->getValue("lastVersion", "");

#if !JUCE_LINUX
	if (lastVersion != getAppVersion())
	{
		welcomeScreen.reset(new WelcomeScreen());
		DialogWindow::showDialog("Welcome", welcomeScreen.get(), getTopLevelComponent(), Colours::black, true);
	}
#endif

	ParameterUI::customAddToContextMenuFunc = MainContentComponent::parameterAddToContextMenu;
	ParameterUI::handleCustomContextMenuResultFunc = MainContentComponent::parameterHandleContextMenuResult;
}

SequenceManagerUI* MainContentComponent::createSequenceManagerUI(const String& name)
{
	return SequenceManagerUI::create(name, ChataigneSequenceManager::getInstance());
}


void MainContentComponent::parameterAddToContextMenu(ControllableUI* ui, PopupMenu* m)
{
	if (ui->controllable.wasObjectDeleted() || ui->controllable->type == Controllable::TRIGGER || ui->controllable->isControllableFeedbackOnly) return;
	
	{
		PopupMenu cvMenu;
		for (auto& g : CVGroupManager::getInstance()->items)
		{
			cvMenu.addItem(g->niceName, [g, ui]() { g->addItemFromParameter((Parameter*)ui->controllable.get()); });
		}
		m->addSubMenu("Add & Link to Custom Variable...", cvMenu);
	}
	
	{
		Module * genericModule = static_cast<ChataigneEngine*>(Engine::mainEngine)->module.get();
		CommandDefinition* commandDef = genericModule->defManager->getCommandDefinitionFor("", "Set Parameter Value");
		static const auto addOutput = [] (MappingLayer* layer, CommandDefinition* commandDef, Controllable* target)
		{
			MappingOutput* output = layer->mapping->om.createItem();
			output->setCommand(commandDef);
			GenericControllableCommand* command = dynamic_cast<GenericControllableCommand*>(output->command.get());
			if (command)
			{
				command->target->setValueFromTarget(target);
			}
			layer->mapping->om.addItem(output);
		};

		PopupMenu seqMenu;
		for (auto& sequence : ChataigneSequenceManager::getInstance()->items)
		{
			PopupMenu layerMenu;
			for (auto& layer : sequence->layerManager->items)
			{
				MappingLayer* mappingLayer = dynamic_cast<MappingLayer*>(layer);
				if (mappingLayer)
				{
					layerMenu.addItem(layer->niceName, [commandDef, mappingLayer, ui]
						{
							addOutput(mappingLayer, commandDef, ui->controllable);
						});
				}
			}

			if (layerMenu.getNumItems() > 0) layerMenu.addSeparator();
			layerMenu.addItem("Create new Mapping", [commandDef, sequence, ui]
				{
					Controllable* controllable = ui->controllable;
					MappingLayer* mappingLayer = nullptr;
					if (controllable->type == Controllable::COLOR)
					{
						mappingLayer = ColorMappingLayer::create(sequence, {});
					}
					else
					{
						Mapping1DLayer * mapping1DLayer = Mapping1DLayer::create(sequence, {});
						if (Parameter* parameter = dynamic_cast<Parameter*>(controllable))
						{
							if (parameter->hasRange() && 
								(dynamic_cast<FloatParameter*>(controllable) || dynamic_cast<IntParameter*>(controllable))
								)
							{
								const Point<float> range{ parameter->minimumValue, parameter->maximumValue };
								mapping1DLayer->automation->valueRange->setPoint(range);
								mapping1DLayer->automation->viewValueRange->setPoint(range);
							}
						}
						mappingLayer = mapping1DLayer;
					}
					mappingLayer->setNiceName(controllable->niceName);
					sequence->layerManager->addItem(mappingLayer);
					addOutput(mappingLayer, commandDef, controllable);
				});

			seqMenu.addSubMenu(sequence->niceName, layerMenu);
		}
		m->addSubMenu("Add & Link to Sequence...", seqMenu);
	}
}

bool MainContentComponent::parameterHandleContextMenuResult(ControllableUI* ui, int result)
{
	return false;
}


//Menubar Component

ChataigneMenuBarComponent::ChataigneMenuBarComponent(MainContentComponent* mainComp, ChataigneEngine* engine) :
	Component("Chataigne Menu Bar"),
	Thread("Sponsors"),
	sponsorsLoaded(false),
	curSponsor(nullptr)
#if !JUCE_MAC
	, menuBarComp(mainComp)
#endif
{
#if !JUCE_MAC
	addAndMakeVisible(menuBarComp);
#endif

	startThread();
}

ChataigneMenuBarComponent::~ChataigneMenuBarComponent()
{
	stopThread(200);
}

void ChataigneMenuBarComponent::paint(Graphics& g)
{
	g.fillAll(BG_COLOR);

	if (curSponsor != nullptr)
	{
		g.setColour(TEXTNAME_COLOR);
		String t = "Thank you " + curSponsor->name + " for the " + (curSponsor->isSponsor ? "sponsorship" : "donation") + " !";
		g.drawFittedText(t, getLocalBounds().removeFromRight(290).reduced(2), Justification::centredRight, 1);
	}
}

void ChataigneMenuBarComponent::resized()
{
	Rectangle<int> r = getLocalBounds();
	r.removeFromRight(300);
#if !JUCE_MAC	
	menuBarComp.setBounds(r);
#endif
}

void ChataigneMenuBarComponent::timerCallback()
{
	if (sponsorsLoaded && sponsors.size() > 0)
	{
		Random r;
		curSponsor = sponsors[r.nextInt(sponsors.size())];
		repaint();
	}
}

void ChataigneMenuBarComponent::run()
{

	URL url = URL("http://benjamin.kuperberg.fr/chataigne/releases/donation.json");

	String result = url.readEntireTextStream(false);

	if (result.isEmpty()) return;

	var data = JSON::parse(result);

	if (data.isObject())
	{
		var sponsorData = data.getProperty("sponsors", var());
		for (int i = 0; i < sponsorData.size(); i++)
		{
			sponsors.add(new DonationData({ sponsorData[i].toString(), true }));
		}

		var donationData = data.getProperty("donation", var());
		for (int i = 0; i < donationData.size(); i++)
		{
			sponsors.add(new DonationData({ donationData[i].toString(), false }));
		}

		sponsorsLoaded = true;

		startTimer(120000); // every 2 minutes

		MessageManager::callAsync([this]() {this->timerCallback(); });
	}

}
