#include "PixLiteSession.h"

PixLiteModule::PixLiteModule() : Module("PixLite Mk3 (Native)")
{
	address = moduleParams.addStringParameter("Device address", "Controller IPv4 address on a trusted network", "");
	media = moduleParams.addStringParameter("Media name", "Stored scene or playlist name without the extension", "");
	for (auto name : { "Read statistics", "Play scene", "Play playlist", "Pause", "Resume", "Next item", "Live", "Blank", "Freeze" })
		actions.add(moduleParams.addTrigger(name, ""));
	result = valuesCC.addStringParameter("Last request", "", "No sample");
	mode = valuesCC.addStringParameter("Mode", "", "");
	temperature = valuesCC.addFloatParameter("Controller temperature", "Degrees Celsius", 0);
	cpu = valuesCC.addFloatParameter("CPU usage", "Percent", 0, 0, 100);
	valid = valuesCC.addBoolParameter("Statistics valid", "The last request returned statistics", false);
	for (auto* value : valuesCC.controllables) value->setControllableFeedbackOnly(true);
	setupIOConfiguration(true, false);
	if (Engine::mainEngine) Engine::mainEngine->addEngineListener(this);
}

PixLiteModule::~PixLiteModule()
{
	if (Engine::mainEngine) Engine::mainEngine->removeEngineListener(this);
	stopTimer();
	PixLite::Session::retire(std::move(session));
}

void PixLiteModule::clearItem()
{
	invalidate();
	stopTimer();
	PixLite::Session::retire(std::move(session));
	Module::clearItem();
}

void PixLiteModule::invalidate()
{
	const ScopedLock lock(gate);
	++revision;
	pending = -1;
	if (session) session->cancel();
	if (!isTimerRunning()) startTimer(25);
}

void PixLiteModule::onContainerParameterChangedInternal(Parameter* p)
{
	if (p == enabled && !enabled->boolValue()) invalidate();
	Module::onContainerParameterChangedInternal(p);
}

bool PixLiteModule::canTrigger() const
{
	return enabled->boolValue() && !isClearing && !isCurrentlyLoadingData
		&& Engine::mainEngine && !Engine::mainEngine->isLoadingFile && !Engine::mainEngine->isClearing;
}

void PixLiteModule::onControllableFeedbackUpdateInternal(ControllableContainer* cc, Controllable* c)
{
	const auto atTrigger = revision.load();
	if (c == address || c == media) invalidate();
	const auto cue = actions.indexOf(dynamic_cast<Trigger*>(c));
	if (cue >= 0 && canTrigger())
	{
		const ScopedLock lock(gate);
		if (!busy && atTrigger == revision && (uncertainAddress.isEmpty() || cue == PixLite::Read))
		{
			busy = true;
			pending = cue;
			triggered = Time::getMillisecondCounterHiRes();
			startTimer(25);
		}
	}
	Module::onControllableFeedbackUpdateInternal(cc, c);
}

// Feedback can run user scripts that disable, retarget or remove this module.
void PixLiteModule::publish(const String& label, const PixLite::Session* completed, unsigned expected)
{
	WeakReference<ControllableContainer> self(this);
	auto current = [&] { return self != nullptr && revision == expected; };
	if (!current()) return;
	valid->setValue(false);
	if (!current()) return;
	mode->setValue(completed ? completed->sample.mode : String());
	if (!current()) return;
	temperature->setValue(completed ? completed->sample.temperature : 0.0);
	if (!current()) return;
	cpu->setValue(completed ? completed->sample.cpu : 0.0);
	if (!current()) return;
	result->setValue(label);
	if (completed && completed->cue == PixLite::Read && current()) valid->setValue(true);
}

void PixLiteModule::timerCallback()
{
	using namespace PixLite;
	WeakReference<ControllableContainer> self(this);
	String label;
	std::unique_ptr<Session> finished;
	unsigned expected;
	bool running = false, showSample = false;
	{
		const ScopedLock lock(gate);
		expected = revision.load();
		if (session && !session->done && !session->expired()) return;
		stopTimer();
		busy = true;
		if (session)
		{
			finished = std::move(session);
			finished->cancel();
			if (finished->outcome == Session::Unknown) uncertainAddress = activeAddress;
			showSample = finished->success && activeRevision == expected;
			if (showSample && finished->cue == Read && activeAddress == uncertainAddress) uncertainAddress.clear();
			if (activeRevision != expected) label = "No sample";
			else if (finished->outcome == Session::Acknowledged)
				label = finished->success ? "Acknowledged" : "Acknowledged, status unavailable";
			else if (finished->outcome == Session::Rejected) label = "Rejected";
			else if (finished->cue == Read) label = finished->success ? finished->sample.model : String("Read failed");
			else label = "Not sent";
		}
		else if (pending >= 0 && canTrigger()
			&& Time::getMillisecondCounterHiRes() - triggered < 1800)
		{
			activeAddress = address->stringValue();
			activeRevision = expected;
			const auto path = operatorPath(activeAddress,
				SystemStats::getEnvironmentVariable("PIXLITE_OPERATOR_PASSWORD", ""));
			if (path.isNotEmpty())
			{
				session = std::make_unique<Session>(path, Cue(pending), media->stringValue(), triggered);
				running = true;
				startTimer(25);
				label = "Pending";
			}
			else label = "Check device address";
		}
		else label = "No sample";
		pending = -1;
		if (uncertainAddress.isNotEmpty() && !running) label = "Unknown, read original controller";
	}
	publish(label, showSample ? finished.get() : nullptr, expected);
	Session::retire(std::move(finished));
	if (self != nullptr && !running)
	{
		const ScopedLock lock(gate);
		busy = false;
	}
}
