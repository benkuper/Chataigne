/*
  ==============================================================================

	MouseModule.cpp
	Created: 12 Mar 2020 3:08:47pm
	Author:  bkupe

  ==============================================================================
*/

#if JUCE_WINDOWS
#include <windows.h>
#define LEFT_DOWN MOUSEEVENTF_LEFTDOWN
#define LEFT_UP MOUSEEVENTF_LEFTUP
#define MIDDLE_DOWN MOUSEEVENTF_MIDDLEDOWN
#define MIDDLE_UP MOUSEEVENTF_MIDDLEUP
#define RIGHT_DOWN MOUSEEVENTF_RIGHTDOWN
#define RIGHT_UP MOUSEEVENTF_RIGHTUP
#define WHEEL MOUSEEVENTF_WHEEL
#define HWHEEL MOUSEEVENTF_HWHEEL
#elif JUCE_MAC
#include "MouseCursorBridge.h"
#include "MouseMacFunctions.h"
#include "MouseModule.h"
#define LEFT_DOWN kCGEventLeftMouseDown
#define LEFT_UP kCGEventLeftMouseUp
#define MIDDLE_DOWN kCGEventOtherMouseDown
#define MIDDLE_UP kCGEventOtherMouseUp
#define RIGHT_DOWN kCGEventRightMouseDown
#define RIGHT_UP kCGEventRightMouseUp
#endif

#ifndef LEFT_DOWN
#define LEFT_DOWN 0
#define LEFT_UP 1
#define MIDDLE_DOWN 2
#define MIDDLE_UP 3
#define RIGHT_DOWN 4
#define RIGHT_UP 5
#define WHEEL 6
#define HWHEEL 7
#endif


MouseModule::MouseModule() :
	Module(getTypeString())
#if JUCE_MAC
	, macExtraButtonsCC("Extra Buttons")
#endif
{
	setupIOConfiguration(true, true);

	updateRate = moduleParams.addIntParameter("Update rate", "The rate at which to update the mouse informations", 50, 1, 200);

	currentScreen = valuesCC.addIntParameter("Current screen", "The index of the screen the pointer is currently on", 0, 0);
	absolutePosition = valuesCC.addPoint2DParameter("Absolute position", "The absolute mouse position from across all screens");
	relativePosition = valuesCC.addPoint2DParameter("Relative position", "The relative mouse position in the current screen");
	leftButtonDown = valuesCC.addBoolParameter("Left button", "Is left button down ?", false);
	middleButtonDown = valuesCC.addBoolParameter("Middle button", "Is middle button down ?", false);
	rightButtonDown = valuesCC.addBoolParameter("Right button", "Is right button down ?", false);
	wheelYDelta = valuesCC.addFloatParameter("Wheel Delta - Vertical", "Data received from a vertical mouse wheel, negative for down.", 0, -2, 2);
	wheelYData = valuesCC.addTrigger("Wheel Data - Vertical", "Has data been received from the vertical mouse wheel?");
	wheelXDelta = valuesCC.addFloatParameter("Wheel Delta - Horizontal", "Data received from a horizontal mouse wheel, negative for right.", 0, -2, 2);
	wheelXData = valuesCC.addTrigger("Wheel Data - Horizontal", "Has data been received from the horizontal mouse wheel?");
	extraButton1 = valuesCC.addBoolParameter("Extra button 1", "Is extra button 1 down ?", false);
	extraButton2 = valuesCC.addBoolParameter("Extra button 2", "Is extra button 2 down ?", false);
#if JUCE_MAC
	cursorContext = valuesCC.addStringParameter("Cursor Context", "Current macOS system cursor shape (arrow, ibeam, pointingHand, etc.)", "unknown");
	rawCursorContext = valuesCC.addStringParameter("Raw Cursor Context", "Raw cursor metadata (size, hotSpot, bytes, hash, and optional image name) for identifying custom cursors", "unknown");
	macExtraButtonsCC.editorIsCollapsed = true;
	valuesCC.addChildControllableContainer(&macExtraButtonsCC, true);
	for (int i = 4; i <= 32; ++i)
		macExtraButtons.add(macExtraButtonsCC.addBoolParameter("Button " + String(i), "Is mouse button " + String(i) + " down ?", false));
#endif
	physicalInput = std::make_unique<KeyboardMouseInput>(moduleParams, *enabled, KeyboardMouseInput::Type::mouse,
		[this](const KeyboardMouseInput::Event& event) { receivePhysicalInput(event); },
		[this] { resetInput(); });

#if JUCE_WINDOWS
	MouseHooker::getInstance()->addListener(this);
#else
	Desktop::getInstance().addGlobalMouseListener(this);
#if JUCE_MAC
	macButtonTap = std::make_unique<mousemac::MacMouseButtonTap>();
	WeakReference<MouseModule> weakThis(this);
	macButtonTapActive = macButtonTap->start([weakThis](int buttonNumber, bool pressed)
	{
		MessageManager::callAsync([weakThis, buttonNumber, pressed]()
		{
			if (weakThis != nullptr)
				weakThis->macMouseButtonChanged(buttonNumber, pressed);
		});
	});
	if (!macButtonTapActive)
		NLOGWARNING(niceName, "Could not create macOS CGEventTap for extra mouse buttons (check Input Monitoring / Accessibility permissions).");
#endif
#endif

	defManager->add(CommandDefinition::createDef(this, "", "Set Cursor Pos", &MouseModuleCommands::create)->addParam("type", MouseModuleCommands::SET_CURSOR_POSITION));
	defManager->add(CommandDefinition::createDef(this, "", "Button Down", &MouseModuleCommands::create)->addParam("type", MouseModuleCommands::BUTTON_DOWN));
	defManager->add(CommandDefinition::createDef(this, "", "Button Up", &MouseModuleCommands::create)->addParam("type", MouseModuleCommands::BUTTON_UP));
	defManager->add(CommandDefinition::createDef(this, "", "Button Click",&MouseModuleCommands::create)->addParam("type", MouseModuleCommands::BUTTON_CLICK));
	defManager->add(CommandDefinition::createDef(this, "", "Mouse Wheel", &MouseModuleCommands::create)->addParam("type", MouseModuleCommands::MOUSE_WHEEL));

	startTimerHz(updateRate->intValue());
}

MouseModule::~MouseModule()
{
	clearItem();
}

void MouseModule::clearItem()
{
	physicalInput.reset();
	stopTimer();
#if JUCE_WINDOWS
	if(MouseHooker::getInstanceWithoutCreating() != nullptr) MouseHooker::getInstance()->removeListener(this);
#else
#if JUCE_MAC
	if (macButtonTap != nullptr)
	{
		macButtonTap->stop();
		macButtonTap.reset();
	}
	macButtonTapActive = false;
#endif
	Desktop::getInstance().removeGlobalMouseListener(this);
#endif

	Module::clearItem();
}

void MouseModule::setCursorPosition(Point<float>& pos, bool isRelative)
{
	if (!enabled->boolValue()) return;

	outActivityTrigger->trigger();

	MessageManagerLock mmLock;
	if (isRelative)
	{
		if (const Displays::Display* d = Desktop::getInstance().getDisplays().getPrimaryDisplay())
		{
			juce::Rectangle<int> r = d->totalArea;
			pos *= Point<float>((float)r.getWidth(), (float)r.getHeight());
		}
	}

	Desktop::getInstance().getMainMouseSource().setScreenPosition(pos);
}

void MouseModule::setWheelData(float wheelDelta, int orientation)
{
	if (!enabled->boolValue()) return;
	outActivityTrigger->trigger();
	NLOG(niceName, "Sent delta of " << wheelDelta << " to " << (orientation == 1 ? "Vertical Wheel" : "Horizontal Wheel"));
#if JUCE_WINDOWS
	int wheelType = (orientation == 1 ? WHEEL : HWHEEL);
	int winWheelTravel = wheelDelta * 515;
	INPUT    Input = { 0 };
	Input.type = INPUT_MOUSE;
	Input.mi.dwFlags = wheelType;
	Input.mi.mouseData = winWheelTravel;
	::SendInput(1, &Input, sizeof(INPUT));
#elif JUCE_MAC
	int32 amount = roundToInt(wheelDelta * 5.0f);
	if (amount == 0 && wheelDelta != 0.0f) amount = wheelDelta > 0.0f ? 1 : -1;
	int32 scrollX = (orientation == 1 ? 0 : amount);
	int32 scrollY = (orientation == 1 ? amount : 0);
	mousemac::sendScrollWheelEvent(scrollX, scrollY);
#endif
}

void MouseModule::setButtonDown(int buttonID)
{
	if (!enabled->boolValue()) return;
	outActivityTrigger->trigger();
#if JUCE_MAC
	if (buttonID >= 3 && buttonID < 32)
	{
		sendButtonEvent(kCGEventOtherMouseDown, buttonID);
		return;
	}
#endif
	sendButtonEvent(buttonID == 0 ? LEFT_DOWN : (buttonID == 1 ? MIDDLE_DOWN : RIGHT_DOWN));
}

void MouseModule::setButtonUp(int buttonID)
{
	if (!enabled->boolValue()) return;
	outActivityTrigger->trigger();
#if JUCE_MAC
	if (buttonID >= 3 && buttonID < 32)
	{
		sendButtonEvent(kCGEventOtherMouseUp, buttonID);
		return;
	}
#endif
	sendButtonEvent(buttonID == 0 ? LEFT_UP : (buttonID == 1 ? MIDDLE_UP : RIGHT_UP));
}

void MouseModule::setButtonClick(int buttonID)
{
	if (!enabled->boolValue()) return;
	setButtonDown(buttonID);
	setButtonUp(buttonID);
}

void MouseModule::sendButtonEvent(int buttonEvent, int buttonNumber)
{
	if (!enabled->boolValue()) return;

#if JUCE_WINDOWS
	INPUT    Input = { 0 };
	// left down 
	Input.type = INPUT_MOUSE;
	Input.mi.dwFlags = buttonEvent;
	::SendInput(1, &Input, sizeof(INPUT));
#elif JUCE_MAC
	juce::Point<float> pos = Desktop::getInstance().getMainMouseSource().getScreenPosition();
	mousemac::sendMouseEvent(buttonEvent, pos.x, pos.y, buttonNumber);
#endif
}


#if JUCE_WINDOWS
void MouseModule::mouseButtonChanged(int button, bool pressed)
{
	if (!enabled->boolValue() || (physicalInput && physicalInput->isSpecific())) return;
	applyButtonChange(button, pressed);
}

void MouseModule::mouseWheelChanged(int wheelDelta, bool horizontal)
{
	if (!enabled->boolValue() || (physicalInput && physicalInput->isSpecific())) return;

	// The module uses negative values for scrolling right.
	applyWheelChange(static_cast<float>(wheelDelta) / WHEEL_DELTA * (horizontal ? -1.0f : 1.0f), horizontal);
}
#endif

void MouseModule::applyButtonChange(int button, bool pressed)
{
	if (logIncomingData->boolValue()) LOG("Mouse button " << button << " " << (pressed ? "down" : "up")
		<< " at " << relativePosition->getPoint().toString());

	inActivityTrigger->trigger();
	if (button == 0) leftButtonDown->setValue(pressed);
	else if (button == 1) rightButtonDown->setValue(pressed);
	else if (button == 2) middleButtonDown->setValue(pressed);
	else if (button == 3) extraButton1->setValue(pressed);
	else if (button == 4) extraButton2->setValue(pressed);

#if JUCE_MAC
	if (button >= 3 && button < 32)
	{
		const int extraIdx = button - 3;
		if (isPositiveAndBelow(extraIdx, macExtraButtons.size()))
			macExtraButtons[extraIdx]->setValue(pressed);
	}
#endif
}

void MouseModule::applyWheelChange(float delta, bool horizontal)
{
	if (delta == 0) return;
	inActivityTrigger->trigger();
	if (horizontal)
	{
		wheelXDelta->setValue(delta);
		wheelXData->trigger();
	}
	else
	{
		wheelYDelta->setValue(delta);
		wheelYData->trigger();
	}
	if (logIncomingData->boolValue()) NLOG(niceName, (horizontal ? "Horizontal" : "Vertical") << " wheel delta " << delta);
}

#if !JUCE_WINDOWS
#if JUCE_MAC
void MouseModule::macMouseButtonChanged(int buttonNumber, bool pressed)
{
	if (!enabled->boolValue() || (physicalInput && physicalInput->isSpecific())) return;
	if (logIncomingData->boolValue())
		NLOG(niceName, "Mouse button " << (buttonNumber + 1) << " " << (pressed ? "down" : "up"));

	inActivityTrigger->trigger();
	updateCursorContext();
	if (buttonNumber == 0) leftButtonDown->setValue(pressed);
	else if (buttonNumber == 1) rightButtonDown->setValue(pressed);
	else if (buttonNumber == 2) middleButtonDown->setValue(pressed);
	else if (buttonNumber == 3) extraButton1->setValue(pressed);
	else if (buttonNumber == 4) extraButton2->setValue(pressed);

	if (buttonNumber >= 3 && buttonNumber < 32)
	{
		const int extraIdx = buttonNumber - 3;
		if (isPositiveAndBelow(extraIdx, macExtraButtons.size()))
			macExtraButtons[extraIdx]->setValue(pressed);
	}
}
#endif

void MouseModule::mouseDown(const MouseEvent& e)
{
	if (!enabled->boolValue() || (physicalInput && physicalInput->isSpecific())) return;
#if JUCE_MAC
	if (macButtonTapActive) return;
#endif

	inActivityTrigger->trigger();
#if JUCE_MAC
	updateCursorContext();
#endif
	leftButtonDown->setValue(e.mods.isLeftButtonDown());
	middleButtonDown->setValue(e.mods.isMiddleButtonDown());
	rightButtonDown->setValue(e.mods.isRightButtonDown());
}


void MouseModule::mouseUp(const MouseEvent& e)
{
	if (!enabled->boolValue() || (physicalInput && physicalInput->isSpecific())) return;
#if JUCE_MAC
	if (macButtonTapActive) return;
#endif

	inActivityTrigger->trigger();
#if JUCE_MAC
	updateCursorContext();
#endif
	leftButtonDown->setValue(false);
	middleButtonDown->setValue(false);
	rightButtonDown->setValue(false);
}

void MouseModule::mouseWheelMove(const MouseEvent& e, const MouseWheelDetails& d)
{
	if (!enabled->boolValue() || (physicalInput && physicalInput->isSpecific())) return;

	inActivityTrigger->trigger();
#if JUCE_MAC
	updateCursorContext();
#endif
	int reversed = d.isReversed ? -1 : 1;
	String revStr = d.isReversed ? "True" : "False";
	if (d.deltaY != 0) {
		wheelYDelta->setValue(d.deltaY * reversed);
		wheelYData->trigger();
		if (logIncomingData->boolValue()) NLOG(niceName, "Y Delta " << d.deltaY << " received. Reversed: " << revStr);
	}
	if (d.deltaX != 0) {
		wheelXDelta->setValue(d.deltaX * reversed * -1);
		wheelXData->trigger();
		if (logIncomingData->boolValue()) NLOG(niceName, "X Delta " << d.deltaX << " received. Reversed: " << revStr);
	}
}
#endif

void MouseModule::receivePhysicalInput(const KeyboardMouseInput::Event& event)
{
	using Event = KeyboardMouseInput::Event;
	if (event.kind == Event::button) applyButtonChange(event.code, event.pressed);
	else if (event.kind == Event::wheel) applyWheelChange(event.delta, event.horizontal);
	else if (event.kind == Event::move)
	{
		auto& desktop = Desktop::getInstance();
		const auto& displays = desktop.getDisplays();
		if (event.absolute)
		{
			auto area = displays.getTotalBounds(false).toFloat();
			if (!event.entireDesktop)
				if (const auto* primary = displays.getPrimaryDisplay()) area = primary->totalArea.toFloat();
			devicePosition = area.getTopLeft() + event.position * (area.getBottomRight() - area.getTopLeft() - Point<float>(1, 1));
		}
		else
		{
			if (!devicePosition) devicePosition = desktop.getMainMouseSource().getScreenPosition();
			*devicePosition += event.position;
		}

		if (const auto* display = displays.getDisplayForPoint(devicePosition->toInt()))
		{
			auto area = display->totalArea.withTrimmedRight(1).withTrimmedBottom(1).toFloat();
			devicePosition = area.getConstrainedPoint(*devicePosition);
		}
	}
}

void MouseModule::resetInput()
{
	devicePosition.reset();
	leftButtonDown->setValue(false);
	rightButtonDown->setValue(false);
	middleButtonDown->setValue(false);
	extraButton1->setValue(false);
	extraButton2->setValue(false);
#if JUCE_MAC
	for (auto* b : macExtraButtons)
		b->setValue(false);
#endif
}

void MouseModule::onContainerParameterChangedInternal(Parameter* p)
{
	Module::onContainerParameterChangedInternal(p);
	if (p == enabled)
	{
		if (enabled->boolValue()) startTimerHz(updateRate->intValue());
		else stopTimer();
	}
}

void MouseModule::onControllableFeedbackUpdateInternal(ControllableContainer* cc, Controllable* c)
{
	Module::onControllableFeedbackUpdateInternal(cc, c);
	if (c == updateRate && enabled->boolValue()) startTimerHz(updateRate->intValue());
}

void MouseModule::updateMouseInfos()
{
	if (!enabled->boolValue()) return;

	const bool specific = physicalInput && physicalInput->isSpecific();
	if (specific && !devicePosition) return;
	Point<float> pos = specific ? *devicePosition : Desktop::getInstance().getMainMouseSource().getScreenPosition();
	absolutePosition->setPoint(pos);

	RectangleList<int> areas = Desktop::getInstance().getDisplays().getRectangleList(false);
	for (int i = 0; i < areas.getNumRectangles(); ++i)
	{
		juce::Rectangle<int> r = areas.getRectangle(i);
		if (r.contains(pos.toInt()))
		{
			currentScreen->setValue(i);
			Point<float> sp = pos - r.getTopLeft().toFloat();
			relativePosition->setPoint(sp.x / r.getWidth(), sp.y / r.getHeight());

		}
	}

#if JUCE_MAC
	updateCursorContext();
#endif
}

#if JUCE_MAC
void MouseModule::updateCursorContext()
{
	const mousemac::CursorContextInfo info = mousemac::detectCursorContext();
	const String name(info.name);
	const String raw(info.raw);
	if (cursorContext->stringValue() != name)
		cursorContext->setValue(name);
	if (rawCursorContext->stringValue() != raw)
		rawCursorContext->setValue(raw);
}
#endif

void MouseModule::timerCallback()
{
	updateMouseInfos();
}
