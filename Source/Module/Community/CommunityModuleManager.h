/*
  ==============================================================================

	CommunityModuleManager.h
	Created: 29 Jan 2019 3:52:46pm
	Author:  bkupe

  ==============================================================================
*/

#pragma once

class CommunityModuleManager :
	public BaseManager<CommunityModuleInfo>,
	public Thread
{
public:
	juce_DeclareSingleton(CommunityModuleManager, true);

	CommunityModuleManager();
	~CommunityModuleManager();

	bool catalogReady = false;

	void run() override;

	var getJSONDataForURL(URL url, int maxAttempts = 3);

	CommunityModuleInfo* getModuleInfoForFolder(const File& folder);

	bool openStreamProgressCallback(int /*bytesSent*/, int /*totalBytes*/);

	InspectableEditor* getEditorInternal(bool isRoot, Array<Inspectable*> inspectables = Array<Inspectable*>()) override;

	static File getCacheFile();
	void loadCache();
	void saveCache(const Array<var>& defs) const;
	void replaceCatalog(const Array<var>& defs, bool fromCache);

private:
	void fetchDefinitionsParallel(const StringArray& urls, Array<var>& outDefs);
};
