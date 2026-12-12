/*
  ==============================================================================

	KeyboardModule.cpp
	Created: 15 Mar 2018 9:36:44am
	Author:  Ben

  ==============================================================================
*/

#include "Module/ModuleIncludes.h"

OrganicApplication::MainWindow* getMainWindow();

#if JUCE_WINDOWS
#include <windows.h>
#define KEY_CTRL VK_CONTROL
#define KEY_ALT VK_MENU
#define KEY_SHIFT VK_SHIFT

#elif JUCE_MAC
#include "KeyboardMacFunctions.h"
#include "KeyboardModule.h"
#define KEY_CTRL 55
#define KEY_ALT 58
#define KEY_SHIFT 57
#else
#define KEY_CTRL 0
#define KEY_ALT 0
#define KEY_SHIFT 0
#endif

KeyboardModule::KeyboardModule() :
	Module(getDefaultTypeString()),
	window(nullptr),
	lastKey(nullptr),
	ctrl(nullptr),
	shift(nullptr),
	command(nullptr),
	combination(nullptr),
	keysCC("Keys")

{
	setupIOConfiguration(true, true);

	lastKey = valuesCC.addStringParameter("Last Key", "Last Key pressed", "");
	lastKey->alwaysNotify = true;
	lastKeyCode = valuesCC.addIntParameter("Last Key Code", "Last Key code pressed", 0);
	lastKeyCode->alwaysNotify = true;

#if JUCE_WINDOWS
	KeyboardHooker::getInstance()->addListener(this);

	for (int i = 0; i <= 255; i++)
	{
		String s = KeyboardHooker::getInstance()->getKeyName(i);
		if (s.isEmpty()) continue;
		String sn = "key" + String(i);
		BoolParameter* p = new BoolParameter(s, "Is this key pressed ?", false);
		p->setCustomShortName(sn);
		keysCC.addParameter(p);
		keyMap.set(i, p);
	}

#else
	window = getMainWindow();
	if (window != nullptr) window->addKeyListener(this);

	combination = valuesCC.addStringParameter("Current Combination", "The current combination in a string representation", "");
	ctrl = valuesCC.addBoolParameter("Ctrl", "Is Control down ?", false);
	shift = valuesCC.addBoolParameter("Shift", "Is shift down ?", false);
	command = valuesCC.addBoolParameter("Command", "Is command down ?", false);
	alt = valuesCC.addBoolParameter("Alt", "Is alt down ?", false);

	for (int i = 33; i < 127; i++)
	{
		String s = KeyPress(i).getTextDescription();
		if (i >= 97 && i <= 122) continue;
		String sn = "key" + String(i - 33);
		BoolParameter* p = new BoolParameter(s, "Is this key pressed ?", false);
		p->setCustomShortName(sn);
		keysCC.addParameter(p);
		keyMap.set(i, p);
	}

#if JUCE_MAC
	macKeyboardTap = std::make_unique<keyboardmac::MacKeyboardTap>();
	WeakReference<KeyboardModule> weakThis(this);
	macKeyboardTapActive = macKeyboardTap->start([weakThis](const keyboardmac::KeyEvent& ev)
	{
		MessageManager::callAsync([weakThis, ev]()
		{
			if (weakThis != nullptr)
				weakThis->macKeyChanged(ev);
		});
	});
	if (!macKeyboardTapActive)
		NLOGWARNING(niceName, "Could not create macOS CGEventTap for global keyboard listening (check Input Monitoring / Accessibility permissions).");
#endif
#endif

	valuesCC.addChildControllableContainer(&keysCC);
	physicalInput = std::make_unique<KeyboardMouseInput>(moduleParams, *enabled, KeyboardMouseInput::Type::keyboard,
		[this](const KeyboardMouseInput::Event& event) { applyKeyChange(event.code, event.pressed); },
		[this] { resetInput(); });

	defManager->add(CommandDefinition::createDef(this, "", "Key Down", &KeyboardModuleCommands::create)->addParam("type", KeyboardModuleCommands::KEY_DOWN));
	defManager->add(CommandDefinition::createDef(this, "", "Key Up", &KeyboardModuleCommands::create)->addParam("type", KeyboardModuleCommands::KEY_UP));
	defManager->add(CommandDefinition::createDef(this, "", "Key hit", &KeyboardModuleCommands::create)->addParam("type", KeyboardModuleCommands::KEY_HIT));
}

KeyboardModule::~KeyboardModule()
{
	clearItem();
}

void KeyboardModule::clearItem()
{
	physicalInput.reset();

#if JUCE_WINDOWS
	if (KeyboardHooker::getInstanceWithoutCreating() != nullptr) KeyboardHooker::getInstance()->removeListener(this);
#else
#if JUCE_MAC
	if (macKeyboardTap != nullptr)
	{
		macKeyboardTap->stop();
		macKeyboardTap.reset();
	}
	macKeyboardTapActive = false;
#endif
	if (window != nullptr) window->removeKeyListener(this);
#endif

	Module::clearItem();
}

void KeyboardModule::sendKeyDown(int keyID)
{
	if (!enabled->boolValue()) return;

	if (!MessageManager::getInstance()->isThisTheMessageThread())
	{
		WeakReference<Inspectable> moduleRef(this);
		MessageManager::getInstance()->callAsync([moduleRef, keyID]()
			{
				if (KeyboardModule* module = dynamic_cast<KeyboardModule*>(moduleRef.get())) module->sendKeyDown(keyID);
			}
		);
		return;
	}

	outActivityTrigger->trigger();

	MessageManagerLock mmLock;

#if JUCE_WINDOWS
	// Set up a generic keyboard event.
	INPUT ip;
	ip.type = INPUT_KEYBOARD;
	ip.ki.wScan = 0; // hardware scan code for key
	ip.ki.time = 0;
	ip.ki.dwExtraInfo = 0;

	ip.ki.wVk = keyID; // virtual-key code for the "a" key
	ip.ki.dwFlags = 0; // 0 for key press
	SendInput(1, &ip, sizeof(INPUT));
#elif JUCE_MAC
	// keyboardmac::sendMacKeyEvent(keyID, true);
#endif
}

void KeyboardModule::sendKeyUp(int keyID)
{
	if (!enabled->boolValue()) return;

	if (!MessageManager::getInstance()->isThisTheMessageThread())
	{
		WeakReference<Inspectable> moduleRef(this);
		MessageManager::getInstance()->callAsync([moduleRef, keyID]()
			{
				if (KeyboardModule* module = dynamic_cast<KeyboardModule*>(moduleRef.get())) module->sendKeyUp(keyID);
			}
		);
		return;
	}

	outActivityTrigger->trigger();

	MessageManagerLock mmLock;

#if JUCE_WINDOWS
	// Set up a generic keyboard event.
	INPUT ip;
	ip.type = INPUT_KEYBOARD;
	ip.ki.wScan = 0; // hardware scan code for key
	ip.ki.time = 0;

	ip.ki.wVk = keyID; // virtual-key code for the "a" key
	ip.ki.dwFlags = KEYEVENTF_KEYUP; // KEYEVENTF_KEYUP for key release
	SendInput(1, &ip, sizeof(INPUT));

#elif JUCE_MAC
	// keyboardmac::sendMacKeyEvent(keyID, false);
#endif

}

void KeyboardModule::sendKeyHit(int keyID, bool ctrlPressed, bool altPressed, bool shiftPressed)
{
	if (!enabled->boolValue()) return;

	if (!MessageManager::getInstance()->isThisTheMessageThread())
	{
		WeakReference<Inspectable> moduleRef(this);
		MessageManager::getInstance()->callAsync([moduleRef, keyID, ctrlPressed, altPressed, shiftPressed]()
			{
				if (KeyboardModule* module = dynamic_cast<KeyboardModule*>(moduleRef.get()))
					module->sendKeyHit(keyID, ctrlPressed, altPressed, shiftPressed);
			}
		);
		return;
	}

	if (ctrlPressed) sendKeyDown(KEY_CTRL);
	if (altPressed) sendKeyDown(KEY_ALT);
	if (shiftPressed) sendKeyDown(KEY_SHIFT);

	sendKeyDown(keyID);
	sendKeyUp(keyID);

	if (ctrlPressed) sendKeyUp(KEY_CTRL);
	if (altPressed) sendKeyUp(KEY_ALT);
	if (shiftPressed) sendKeyUp(KEY_SHIFT);

	outActivityTrigger->trigger();
}



#if JUCE_WINDOWS
void KeyboardModule::keyChanged(int keyCode, bool pressed)
{
	if (!enabled->boolValue() || (physicalInput && physicalInput->isSpecific())) return;
	applyKeyChange(keyCode, pressed);
}
#endif

void KeyboardModule::applyKeyChange(int keyCode, bool pressed)
{
#if JUCE_WINDOWS
	const auto name = KeyboardHooker::getInstance()->getKeyName(keyCode);
#else
	using Input = KeyboardMouseInput;
	const bool isModifier = keyCode >= Input::leftControl && keyCode <= Input::rightCommand;
	String name;
	if (isModifier)
	{
		if (pressed) pressedModifiers.addIfNotAlreadyThere(keyCode);
		else pressedModifiers.removeFirstMatchingValue(keyCode);
		const char* names[] = { "Left Ctrl", "Left Shift", "Left Alt", "Left Command",
			"Right Ctrl", "Right Shift", "Right Alt", "Right Command" };
		name = names[keyCode - Input::leftControl];
	}
	else
	{
		name = KeyPress(keyCode).getTextDescription();
	}

	const bool controlDown = pressedModifiers.contains(Input::leftControl) || pressedModifiers.contains(Input::rightControl);
	const bool shiftDown = pressedModifiers.contains(Input::leftShift) || pressedModifiers.contains(Input::rightShift);
	const bool altDown = pressedModifiers.contains(Input::leftAlt) || pressedModifiers.contains(Input::rightAlt);
	const bool commandDown = pressedModifiers.contains(Input::leftCommand) || pressedModifiers.contains(Input::rightCommand);
	ctrl->setValue(controlDown);
	shift->setValue(shiftDown);
	alt->setValue(altDown);
	command->setValue(commandDown);

	ModifierKeys modifiers;
	if (controlDown) modifiers = modifiers.withFlags(ModifierKeys::ctrlModifier);
	if (shiftDown) modifiers = modifiers.withFlags(ModifierKeys::shiftModifier);
	if (altDown) modifiers = modifiers.withFlags(ModifierKeys::altModifier);
#if JUCE_MAC
	if (commandDown) modifiers = modifiers.withFlags(ModifierKeys::commandModifier);
#endif
	combination->setValue(!pressed ? String() : isModifier ? name : KeyPress(keyCode, modifiers, 0).getTextDescription());
#endif
	inActivityTrigger->trigger();
	if (logIncomingData->boolValue())
	{
		NLOG(niceName, "Key " << String(pressed ? "pressed" : "released") << " : " << name << " (keyCode : " << keyCode << ")");
	}

#if JUCE_WINDOWS
	lastKey->setValue(pressed ? name : "");
#else
	lastKey->setValue(pressed ? (keyCode >= ' ' && keyCode <= '~' ? name.toLowerCase() : name) : String());
#endif
	lastKeyCode->setValue(pressed ? keyCode : -1);

	if (keyMap.contains(keyCode)) keyMap[keyCode]->setValue(pressed);
}

void KeyboardModule::resetInput()
{
	for (HashMap<int, BoolParameter*>::Iterator it(keyMap); it.next();)
		it.getValue()->setValue(false);
	lastKey->setValue("");
	lastKeyCode->setValue(-1);
#if !JUCE_WINDOWS
	pressedModifiers.clear();
	combination->setValue("");
	ctrl->setValue(false);
	shift->setValue(false);
	command->setValue(false);
	alt->setValue(false);
#endif
}

#if !JUCE_WINDOWS
#if JUCE_MAC
void KeyboardModule::macKeyChanged(const keyboardmac::KeyEvent& ev)
{
	if (!enabled->boolValue() || (physicalInput && physicalInput->isSpecific())) return;

	const bool isCtrl = (ev.flags & kCGEventFlagMaskControl) != 0;
	const bool isShift = (ev.flags & kCGEventFlagMaskShift) != 0;
	const bool isCmd = (ev.flags & kCGEventFlagMaskCommand) != 0;
	const bool isAlt = (ev.flags & kCGEventFlagMaskAlternate) != 0;

	ctrl->setValue(isCtrl);
	shift->setValue(isShift);
	command->setValue(isCmd);
	alt->setValue(isAlt);

	if (ev.type == 2) // flagsChanged
	{
		inActivityTrigger->trigger();
		return;
	}

	int ascii = 0;
	String keyName;
	if (ev.unicodeLen > 0 && ev.unicodeChar >= 33 && ev.unicodeChar < 127)
	{
		ascii = (int)ev.unicodeChar;
		keyName = String::charToString((juce_wchar)ev.unicodeChar);
	}
	else
	{
		ascii = keyboardmac::cgKeyCodeToAscii(ev.cgKeyCode);
		keyName = keyboardmac::cgKeyCodeToName(ev.cgKeyCode);
	}

	int upperAscii = (ascii >= 'a' && ascii <= 'z') ? (ascii - 32) : ascii;
	const bool pressed = (ev.type == 0);

	if (logIncomingData->boolValue())
		NLOG(niceName, "Key " << String(pressed ? "pressed" : "released") << " : " << keyName << " (cgKeyCode : " << (int)ev.cgKeyCode << ")");

	if (upperAscii >= 33 && upperAscii < 127 && keyMap.contains(upperAscii))
		keyMap[upperAscii]->setValue(pressed);

	if (pressed)
	{
		lastKey->setValue(keyName.toLowerCase());
		lastKeyCode->setValue(upperAscii > 0 ? upperAscii : (int)ev.cgKeyCode);

		StringArray comboParts;
		if (isCtrl) comboParts.add("ctrl");
		if (isAlt) comboParts.add("alt");
		if (isShift) comboParts.add("shift");
		if (isCmd) comboParts.add("command");
		comboParts.add(keyName);
		combination->setValue(comboParts.joinIntoString(" + "));
	}
	else
	{
		lastKey->setValue("");
		lastKeyCode->setValue(-1);
		combination->setValue("");
	}

	inActivityTrigger->trigger();
}
#endif

bool KeyboardModule::keyPressed(const KeyPress& key, juce::Component* originatingComponent)
{
	if (!enabled->boolValue() || (physicalInput && physicalInput->isSpecific())) return false;
#if JUCE_MAC
	if (macKeyboardTapActive) return false;
#endif

	char k = (char)key.getTextCharacter();
	String ks = String::fromUTF8(&k, 1);
	lastKey->setValue(ks.toLowerCase());
	lastKeyCode->setValue(key.getKeyCode());

	shift->setValue(key.getModifiers().isShiftDown());
	ctrl->setValue(key.getModifiers().isCtrlDown());
	command->setValue(key.getModifiers().isCommandDown());
	alt->setValue(key.getModifiers().isAltDown());

	combination->setValue(key.getTextDescription());

	inActivityTrigger->trigger();

	return false;
}

bool KeyboardModule::keyStateChanged(bool isKeyDown, juce::Component* originatingComponent)
{
	if (!enabled->boolValue() || (physicalInput && physicalInput->isSpecific())) return false;
#if JUCE_MAC
	if (macKeyboardTapActive) return false;
#endif

	for (int i = 33; i < 127; i++)
	{
		int index = i - 33;
		if (i >= 97 && i <= 122) continue;
		if (i > 122) index -= 26;
		if (BoolParameter* bp = isPositiveAndBelow(index, keysCC.controllables.size())
			? dynamic_cast<BoolParameter*>(keysCC.controllables[index]) : nullptr)
		{
			bp->setValue(KeyPress::createFromDescription(bp->niceName).isCurrentlyDown());
		}
	}

	if (!isKeyDown)
	{
		lastKey->setValue("");
		lastKeyCode->setValue(-1);
		combination->setValue("");
		ctrl->setValue(false);
		shift->setValue(false);
		command->setValue(false);
		alt->setValue(false);
		inActivityTrigger->trigger();
	}
	return false;
}

#endif
