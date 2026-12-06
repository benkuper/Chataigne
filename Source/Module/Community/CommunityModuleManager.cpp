/*
  ==============================================================================

	CommunityModuleManager.cpp
	Created: 29 Jan 2019 3:52:46pm
	Author:  bkupe

  ==============================================================================
*/

juce_ImplementSingleton(CommunityModuleManager)

CommunityModuleManager::CommunityModuleManager() :
	BaseManager("Community Modules"),
	Thread("communityModules")
{
	userCanAddItemsManually = false;
	selectItemWhenCreated = false;

	// Never load cache synchronously here: ModuleFactory may call getInstance()
	// while ModuleManager::factory is still null (re-entrant init).
	MessageManager::callAsync([]()
	{
		if (CommunityModuleManager* m = CommunityModuleManager::getInstanceWithoutCreating())
		{
			m->loadCache();
			if (m->items.size() > 0)
				m->queuedNotifier.addMessage(new ContainerAsyncEvent(ContainerAsyncEvent::ControllableContainerNeedsRebuild, m));
		}
	});

	startThread();
}

CommunityModuleManager::~CommunityModuleManager()
{
	stopThread(5000);
}

File CommunityModuleManager::getCacheFile()
{
	return File::getSpecialLocation(File::userDocumentsDirectory)
		.getChildFile("Chataigne/communityModulesCache.json");
}

void CommunityModuleManager::loadCache()
{
	File f = getCacheFile();
	if (!f.existsAsFile()) return;

	var data = JSON::parse(f);
	if (!data.isArray() || data.size() == 0) return;

	Array<var> defs;
	for (int i = 0; i < data.size(); ++i)
		defs.add(data[i]);

	replaceCatalog(defs, true);
}

void CommunityModuleManager::saveCache(const Array<var>& defs) const
{
	File f = getCacheFile();
	f.getParentDirectory().createDirectory();

	var list;
	for (auto& d : defs)
		list.append(d);

	f.replaceWithText(JSON::toString(list, true));
}

void CommunityModuleManager::replaceCatalog(const Array<var>& defs, bool fromCache)
{
	clear();

	for (auto& def : defs)
	{
		if (!def.isObject()) continue;
		String moduleName = def.getProperty("name", "").toString();
		if (moduleName.isEmpty()) continue;
		addItem(new CommunityModuleInfo(moduleName, def), var(), false);
	}

	bool showUpdate = false;
	for (auto& i : items)
	{
		i->updateLocalData(true);
		if (i->isLocal->boolValue() && i->status == CommunityModuleInfo::NEW_VERSION_AVAILABLE)
			showUpdate = true;
	}

	catalogReady = true;

	if (!fromCache && showUpdate)
		LOG("Some Community Modules have an update available. Quick quick, check it out !");
}

void CommunityModuleManager::fetchDefinitionsParallel(const StringArray& urls, Array<var>& outDefs)
{
	outDefs.clearQuick();
	if (urls.isEmpty()) return;

	const int n = urls.size();
	std::vector<var> slots((size_t)n);
	CriticalSection writeLock;
	WaitableEvent jobsDone;
	std::atomic<int> remaining{ n };

	// Keep concurrency modest — GitHub/raw + JUCE HTTPS get flaky with large bursts.
	ThreadPool pool(6);

	for (int i = 0; i < n; ++i)
	{
		const String url = urls[i];
		pool.addJob([this, url, i, &slots, &writeLock, &remaining, &jobsDone]()
			{
				var data;
				if (!threadShouldExit() && url.isNotEmpty())
					data = getJSONDataForURL(URL(url), 3);

				{
					ScopedLock sl(writeLock);
					slots[(size_t)i] = data;
				}

				if (remaining.fetch_sub(1) == 1)
					jobsDone.signal();
			});
	}

	while (remaining.load() > 0 && !threadShouldExit())
		jobsDone.wait(50);

	pool.removeAllJobs(true, 2000);

	int failCount = 0;
	for (int i = 0; i < n; ++i)
	{
		const var& data = slots[(size_t)i];
		if (!data.isObject())
		{
			++failCount;
			continue;
		}

		if (data.getProperty("name", "").toString().isEmpty())
		{
			++failCount;
			continue;
		}

		outDefs.add(data);
	}

	if (failCount > 0 && !threadShouldExit())
		LOGWARNING("Failed to fetch " + String(failCount) + " / " + String(n) + " community module definitions.");
}

void CommunityModuleManager::run()
{
	var data = getJSONDataForURL(URL("https://benjamin.kuperberg.fr/chataigne/releases/modules.json"), 3);

	if (threadShouldExit()) return;

	if (!data.isObject())
	{
		LOGWARNING("Error fetching community modules, wrong data format.");
		return;
	}

	var defs = data.getProperty("definitions", var());
	if (!defs.isArray()) return;

	StringArray urls;
	for (int i = 0; i < defs.size(); ++i)
	{
		String defURL = defs[i].toString();
		if (defURL.isNotEmpty())
			urls.add(defURL);
	}

	Array<var> moduleDefs;
	fetchDefinitionsParallel(urls, moduleDefs);

	if (threadShouldExit()) return;

	// Don't overwrite a good cached catalog with a sparse/partial refresh.
	const int expected = urls.size();
	const int got = moduleDefs.size();
	if (got == 0)
	{
		LOGWARNING("Community module refresh returned no definitions; keeping previous catalog.");
		return;
	}

	if (catalogReady && expected > 0 && got < expected * 3 / 4)
	{
		LOGWARNING("Community module refresh incomplete (" + String(got) + "/" + String(expected)
			+ "); keeping previous catalog.");
		return;
	}

	saveCache(moduleDefs);
	LOG("Finished fetching Community modules (" + String(got) + "/" + String(expected) + ").");

	Array<var> defsCopy = moduleDefs;
	MessageManager::callAsync([defsCopy]()
		{
			if (CommunityModuleManager* m = CommunityModuleManager::getInstanceWithoutCreating())
			{
				m->replaceCatalog(defsCopy, false);
				m->queuedNotifier.addMessage(new ContainerAsyncEvent(ContainerAsyncEvent::ControllableContainerNeedsRebuild, m));
			}
		});
}

var CommunityModuleManager::getJSONDataForURL(URL url, int maxAttempts)
{
	maxAttempts = jmax(1, maxAttempts);

	for (int attempt = 1; attempt <= maxAttempts; ++attempt)
	{
		if (threadShouldExit()) return var();

		StringPairArray responseHeaders;
		int statusCode = 0;

		std::unique_ptr<InputStream> stream(url.createInputStream(
			URL::InputStreamOptions(URL::ParameterHandling::inAddress)
			.withExtraHeaders("Cache-Control: no-cache\r\nUser-Agent: Chataigne\r\nAccept: application/json,text/plain,*/*")
			.withConnectionTimeoutMs(8000)
			.withProgressCallback(std::bind(&CommunityModuleManager::openStreamProgressCallback, this, std::placeholders::_1, std::placeholders::_2))
			.withResponseHeaders(&responseHeaders)
			.withStatusCode(&statusCode)
		));

		if (threadShouldExit()) return var();

		if (stream != nullptr && (statusCode == 0 || statusCode == 200))
		{
			String content = stream->readEntireStreamAsString();
			var parsed = JSON::parse(content);
			if (parsed.isObject() || parsed.isArray())
				return parsed;
		}

		if (attempt < maxAttempts)
			Thread::sleep(150 * attempt);
	}

	return var();
}

CommunityModuleInfo* CommunityModuleManager::getModuleInfoForFolder(const File& folder)
{
	for (auto& i : items) if (i->localModuleFolder == folder) return i;
	return nullptr;
}

bool CommunityModuleManager::openStreamProgressCallback(int, int)
{
	return !threadShouldExit();
}

InspectableEditor* CommunityModuleManager::getEditorInternal(bool isRoot, Array<Inspectable*> inspectables)
{
	return new CommunityModuleManagerEditor(this, isRoot);
}
