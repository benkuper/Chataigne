/*
  ==============================================================================

    ModuleChooserUI.cpp
    Created: 13 Mar 2017 4:22:50pm
    Author:  Ben-Portable

  ==============================================================================
*/

ModuleChooserUI::ModuleChooserUI(bool includeCVModule) :
	includeCVModule(includeCVModule),
	filterModuleFunc(nullptr)
{
	ModuleManager::getInstance()->addAsyncManagerListener(this);
	ModuleManager::getInstance()->addAsyncContainerListener(this);
	if (includeCVModule)
	{
		CVGroupManager::getInstance()->addAsyncManagerListener(this);
		CVGroupManager::getInstance()->addAsyncContainerListener(this);
	}
	addListener(this);


	buildModuleBox();
}

ModuleChooserUI::~ModuleChooserUI()
{
	ModuleManager::getInstance()->removeAsyncManagerListener(this);
	ModuleManager::getInstance()->removeAsyncContainerListener(this);

	if (includeCVModule)
	{
		CVGroupManager::getInstance()->removeAsyncManagerListener(this);
		CVGroupManager::getInstance()->removeAsyncContainerListener(this);
	}
}


void ModuleChooserUI::buildModuleBox()
{
	clear(dontSendNotification);
	if (allowNone) addItem("None", -1);
	if (ModuleManager::getInstanceWithoutCreating() == nullptr)
	{
		setInterceptsMouseClicks(getNumItems() > 0, false);
		chooserListeners.call(&ChooserListener::moduleListChanged, this);
		return;
	}
	for (auto &m : ModuleManager::getInstance()->items)
	{
		if (filterModuleFunc != nullptr)
		{
			if (!filterModuleFunc(m)) continue;
		}

		int id = ModuleManager::getInstance()->items.indexOf(m) + 1;
		addItem(m->niceName, id);
	}

	if (includeCVModule)
	{
		if (filterModuleFunc == nullptr || filterModuleFunc(CVGroupManager::getInstance()->module.get())) addItem("Custom Variables", 1000);
	}
	
	setInterceptsMouseClicks(getNumItems() > 0, false);
	//repaint();

	chooserListeners.call(&ChooserListener::moduleListChanged, this);
}

void ModuleChooserUI::setModuleSelected(Module * m, bool silent)
{
	const auto notify = silent ? dontSendNotification : sendNotification;
	if (m == nullptr)
	{
		setSelectedId(allowNone ? -1 : 0, notify);
		return;
	}
	if (m == CVGroupManager::getInstance()->module.get()) setSelectedId(1000, notify);
	else setSelectedId(ModuleManager::getInstance()->items.indexOf(m) + 1, notify);
}

void ModuleChooserUI::comboBoxChanged(ComboBox *)
{
	Module* m = nullptr;
	const int id = getSelectedId();
	if (id == 1000) m = CVGroupManager::getInstance()->module.get();
	else if (id > 0) m = ModuleManager::getInstance()->items[id - 1];

	chooserListeners.call(&ChooserListener::selectedModuleChanged, this, m);
	
}

void ModuleChooserUI::newMessage(const ModuleManager::ManagerEvent &)
{
	//Rebuild module for any type of manager event
	buildModuleBox();
}


void ModuleChooserUI::newMessage(const CVGroupManager::ManagerEvent&)
{
	//Rebuild module for any type of manager event
	buildModuleBox();
}

void ModuleChooserUI::newMessage(const ContainerAsyncEvent & e)
{
	if (e.type == ContainerAsyncEvent::ChildStructureChanged) buildModuleBox();
}