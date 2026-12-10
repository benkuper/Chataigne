/*
  ==============================================================================

	InputSystemManager.cpp
	Created: 17 Jun 2018 5:57:00pm
	Author:  Ben

  ==============================================================================
*/

juce_ImplementSingleton(InputSystemManager)

InputSystemManager::InputSystemManager() :
	Thread("ISM"),
	isBeingDestroyed(false),
	inputQueuedNotifier(10)
{

	isInit = SDL_Init(SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) == 0;

	if (!isInit)
	{
		LOGERROR("Could not init Input System Manager : " << SDL_GetError());
		return;
	}

	checkDevices();

#if JUCE_MAC
	// The macOS IOKit backend services the run loop that initialized SDL.
	startTimerHz(50);
#else
	startThread();
	startTimerHz(1);
#endif
}

InputSystemManager::~InputSystemManager()
{
	isBeingDestroyed = true;
	stopTimer();
	stopThread(1000);
	gamepads.clear();
	SDL_Quit();
}

void InputSystemManager::checkDevices()
{
	Array<Gamepad*> gamepadsToRemove;
	for (auto& g : gamepads)
	{
		//check removed devices
		if (g->joystick != nullptr)
		{
			if (!SDL_JoystickGetAttached(g->joystick)) gamepadsToRemove.add(g);
		}
		else
		{
			if (!SDL_GameControllerGetAttached(g->gamepad)) gamepadsToRemove.add(g);
		}
	}
	for (auto& g : gamepadsToRemove) removeGamepad(g);

	Array<SDL_JoystickID> openedIDs;
	for (auto* g : gamepads) openedIDs.add(g->getDevID());

	OwnedArray<Gamepad> openedGamepads;
	Array<SDL_JoystickID> failedThisScan;
	StringArray newErrors;
	{
		// Keep SDL's indices stable from enumeration through open. Dispatch callbacks unlocked.
		SDL_LockJoysticks();
		const juce::ScopeGuard unlock{ [] { SDL_UnlockJoysticks(); } };
		const int numDevices = SDL_NumJoysticks();
		if (numDevices < 0) return;

		for (int i = 0; i < numDevices; ++i)
		{
			const auto id = SDL_JoystickGetDeviceInstanceID(i);
			if (id < 0 || openedIDs.contains(id)) continue;

			const bool isGamepad = SDL_IsGameController(i) == SDL_TRUE;
			if (isGamepad)
			{
				if (auto* controller = SDL_GameControllerOpen(i))
				{
					openedGamepads.add(new Gamepad(controller));
					continue;
				}
			}
			else if (auto* joystick = SDL_JoystickOpen(i))
			{
				openedGamepads.add(new Gamepad(joystick));
				continue;
			}

			// Retry on the next scan, but only report the first consecutive failure for this connection.
			failedThisScan.add(id);
			if (!failedDeviceOpens.contains(id))
				newErrors.add(String(isGamepad ? "Unable to open gamepad : " : "Unable to open joystick : ") + SDL_GetError());
		}
	}

	failedDeviceOpens.swapWith(failedThisScan);
	for (const auto& error : newErrors) LOG(error);
	while (!openedGamepads.isEmpty()) addGamepad(openedGamepads.removeAndReturn(0));
}

Gamepad* InputSystemManager::addGamepad(Gamepad* g)
{
	gamepads.add(g);
	LOG("Gamepad added : " << g->getName());
	inputListeners.call(&InputManagerListener::gamepadAdded, g);
	inputQueuedNotifier.addMessage(new InputSystemEvent(InputSystemEvent::GAMEPAD_ADDED, g));
	return g;
}

void InputSystemManager::removeGamepad(Gamepad* g)
{
	if (!gamepads.contains(g)) return;
	gamepads.removeObject(g, false);

	LOG("Gamepad removed : " << g->getName());

	inputListeners.call(&InputManagerListener::gamepadRemoved, g);
	inputQueuedNotifier.addMessage(new InputSystemEvent(InputSystemEvent::GAMEPAD_REMOVED, g));
	delete g;

}


Gamepad* InputSystemManager::getGamepadForID(SDL_JoystickGUID id)
{
	for (auto& g : gamepads)
	{
		const auto guid = g->getGUID();
		bool isTheSame = true;
		for (int i = 0; i < 16; ++i) if (guid.data[i] != id.data[i]) isTheSame = false;;
		if (isTheSame) return g;
	}
	return nullptr;
}

Gamepad* InputSystemManager::getGamepadForName(String name)
{
	for (auto& g : gamepads) if (g->getName() == name) return g;
	return nullptr;
}


void InputSystemManager::run()
{
	while (!threadShouldExit())
	{
		wait(20); //50fps
		if (!threadShouldExit()) updateGamepads();
	}
}

void InputSystemManager::updateGamepads()
{
	SDL_JoystickUpdate();
	if (Engine::mainEngine == nullptr || Engine::mainEngine->isClearing || Engine::mainEngine->isLoadingFile) return;

	// An enumerated device may fail to open. It must not stall devices that did open.
	const ScopedLock lock(gamepads.getLock());
	for (auto* g : gamepads) g->update();
}

void InputSystemManager::timerCallback()
{
#if JUCE_MAC
	updateGamepads();
	if (--ticksUntilDeviceCheck != 0) return;
	ticksUntilDeviceCheck = 50;
#endif
	checkDevices();
}

Gamepad::Gamepad(SDL_GameController* gamepad) :
	gamepad(gamepad),
	joystick(nullptr)
{

}

Gamepad::Gamepad(SDL_Joystick* joystick) :
	gamepad(nullptr),
	joystick(joystick)
{
}

Gamepad::~Gamepad()
{
	masterReference.clear();
	if (gamepad != nullptr) SDL_GameControllerClose(gamepad);
	else if (joystick != nullptr) SDL_JoystickClose(joystick);

}

void Gamepad::update()
{
	int numAxes = joystick != nullptr ? SDL_JoystickNumAxes(joystick) : SDL_CONTROLLER_AXIS_MAX;
	int numButtons = joystick != nullptr ? SDL_JoystickNumButtons(joystick) : SDL_CONTROLLER_BUTTON_MAX;

	Array<float> axes;
	Array<bool> buttons;

	for (int i = 0; i < numAxes; ++i)
	{
		float val = joystick != nullptr ? (float)SDL_JoystickGetAxis(joystick, i) : (float)SDL_GameControllerGetAxis(gamepad, (SDL_GameControllerAxis)i);
		axes.add(val);
	}

	for (int i = 0; i < numButtons; ++i)
	{
		bool val = joystick != nullptr ? (SDL_JoystickGetButton(joystick, i) > 0) : (SDL_GameControllerGetButton(gamepad, (SDL_GameControllerButton)i) > 0);
		buttons.add(val);
	}

	auto safeThis = WeakReference<Gamepad>(this);
	MessageManager::callAsync([safeThis, axes, buttons]()
		{
			if (safeThis == nullptr)
				return;

			safeThis->gamepadListeners.call(&GamepadListener::gamepadValuesUpdated, axes, buttons);
		});
}

SDL_JoystickID Gamepad::getDevID()
{
	return joystick != nullptr ? SDL_JoystickInstanceID(joystick) : SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(gamepad));
}

SDL_JoystickGUID Gamepad::getGUID()
{
	return SDL_JoystickGetGUID(joystick != nullptr ? joystick : SDL_GameControllerGetJoystick(gamepad));
}

String Gamepad::getName()
{
	return joystick != nullptr ? SDL_JoystickName(joystick) : SDL_GameControllerName(gamepad);
}

String Gamepad::getAxisName(int index)
{
	return "Axis " + String(index + 1);// : SDL_GameControllerGetStringForAxis((SDL_GameControllerAxis)index);
}

String Gamepad::getButtonName(int index)
{
	return "Button " + String(index + 1);//joystick != nullptr ? SDL_GameControllerGetStringForButton((SDL_GameControllerButton)index);
}

//GAMEPAD PARAMETER

GamepadParameter::GamepadParameter(const String& name, const String& description) :
	Parameter(Controllable::CUSTOM, name, description, var(), var(), var()),
	gamepad(nullptr)
{
	for (int i = 0; i < 16; i++)
	{
		value.append(0);
		defaultValue.append(0);
	}
}

GamepadParameter::~GamepadParameter()
{


}

void GamepadParameter::setGamepad(Gamepad* j)
{
	if (j == gamepad) return;
	if (gamepad != nullptr && !gamepad.wasObjectDeleted())
	{
		//gamepad->removeGamepadListener(this);
	}

	gamepad = j;

	if (gamepad != nullptr && !gamepad.wasObjectDeleted())
	{

		//gamepad->addGamepadListener(this);
		var val;
		ghostID = gamepad->getGUID();
		ghostName = gamepad->getName();
		for (int i = 0; i < 16; ++i) val.append((int)ghostID.data[i]);
		setValue(val, false, true);

	}
	else
	{
		var val;
		for (int i = 0; i < 16; ++i) val.append(0);
		setValue(val, false, true);
	}
}

var GamepadParameter::getJSONDataInternal()
{
	var data = Parameter::getJSONDataInternal();
	data.getDynamicObject()->setProperty("deviceName", ghostName);
	return data;
}

void GamepadParameter::loadJSONDataInternal(var data)
{
	if (data.isArray())
	{
		for (int i = 0; i < 16; ++i) ghostID.data[i] = (uint8_t)(int)data[i];
		setGamepad(InputSystemManager::getInstance()->getGamepadForID(ghostID));
	}

	if (gamepad == nullptr)
	{
		ghostName = data.getProperty("deviceName", "");
		setGamepad(InputSystemManager::getInstance()->getGamepadForName(ghostName));
	}
}

ControllableUI* GamepadParameter::createDefaultUI(Array<Controllable*> controllables)
{
	Array<GamepadParameter*> parameters = Inspectable::getArrayAs<Controllable, GamepadParameter>(controllables);
	if (parameters.size() == 0) parameters.add(this);
	return new GamepadParameterUI(parameters);
}
