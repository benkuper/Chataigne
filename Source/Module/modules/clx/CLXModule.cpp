/*
  ==============================================================================

	CLXModule.cpp
	Created: 30 Nov 2026
	Author:  medcelerate

  ==============================================================================
*/

#include "Module/ModuleIncludes.h"

// msgpack11 is vendored as source; Chataigne compiles module sources through unity files, so it is built here.
#include "../../../../External/msgpack11/msgpack11.hpp"
#include "../../../../External/msgpack11/msgpack11.cpp"

// Converts a MessagePack value to a var. Binary blobs become MemoryBlocks; nil and ext are dropped.
static var clxToVar(const msgpack11::MsgPack& m)
{
	if (m.is_bool()) return m.bool_value();
	if (m.is_float32() || m.is_float64()) return m.number_value();
	if (m.is_int()) return (int64)m.int64_value();
	if (m.is_string()) return String::fromUTF8(m.string_value().data(), (int)m.string_value().size());

	if (m.is_binary())
	{
		const msgpack11::MsgPack::binary& b = m.binary_items();
		return var(b.data(), b.size());
	}

	if (m.is_array())
	{
		Array<var> result;
		for (const auto& item : m.array_items()) result.add(clxToVar(item));
		return result;
	}

	if (m.is_object())
	{
		DynamicObject::Ptr result = new DynamicObject();
		for (const auto& kv : m.object_items())
		{
			if (!kv.first.is_string() || kv.first.string_value().empty()) continue;
			result->setProperty(String::fromUTF8(kv.first.string_value().data(), (int)kv.first.string_value().size()), clxToVar(kv.second));
		}
		return var(result.get());
	}

	return var();
}

// CLX payloads are a single top-level map; anything else is ignored.
static var clxUnpackMap(const char* data, size_t size)
{
	if (size == 0) return var();

	try
	{
		std::string err;
		msgpack11::MsgPack m = msgpack11::MsgPack::parse(data, size, err);
		if (!err.empty() || !m.is_object()) return var();
		return clxToVar(m);
	}
	catch (std::exception&)
	{
		return var();
	}
}

static void clxSet(Parameter* p, const var& data, const Identifier& key)
{
	if (!data.hasProperty(key)) return;
	const var& v = data[key];
	if (p->type == Controllable::STRING) p->setValue(v.toString());
	else if (p->type == Controllable::INT) p->setValue((int)v);
	else if (p->type == Controllable::BOOL) p->setValue((bool)v);
	else p->setValue((double)v);
}

CLXModule::DeckValues::DeckValues(int deckNumber) :
	ControllableContainer("Deck " + String(deckNumber))
{
	pitch = addFloatParameter("Pitch", "Track pitch or velocity", 0);
	position = addFloatParameter("Position", "Playhead position, in seconds", 0);
	beatPosition = addFloatParameter("Beat Position", "Beatgrid position, in beats", 0);
	barPosition = addFloatParameter("Bar Position", "Beatgrid position, in bars", 0);
	normalizedPosition = addFloatParameter("Normalized Position", "Playhead position relative to the track length", 0, 0, 1);
	bpm = addFloatParameter("BPM", "Current BPM of the track", 0, 0);
	length = addFloatParameter("Length", "Track duration, in seconds", 0, 0);
	eqLow = addFloatParameter("EQ Low", "Low EQ gain level", 0);
	eqMid = addFloatParameter("EQ Mid", "Mid EQ gain level", 0);
	eqHigh = addFloatParameter("EQ High", "High EQ gain level", 0);
	beat = addIntParameter("Beat", "Current beat in the bar (1-4)", 0, 0, 4);
	inLoop = addBoolParameter("In Loop", "Whether the deck is currently in a loop", false);
	title = addStringParameter("Title", "Track title", "");
	artist = addStringParameter("Artist", "Track artist", "");
	album = addStringParameter("Album", "Track album", "");
	filePath = addStringParameter("File Path", "Path to the loaded track file", "");
}

CLXModule::CLXModule() :
	Module(getDefaultTypeString()),
	Thread("CLX"),
	mixerCC("Mixer"),
	eventCC("Event"),
	leaderCC("Leader")
{
	port = moduleParams.addIntParameter("Port", "UDP port to listen on. CLX default is 3650", defaultPort, 1, 65535);
	multicastMode = moduleParams.addBoolParameter("Multicast", "If checked, also join the multicast group below", true);
	multicastAddress = moduleParams.addStringParameter("Multicast Address", "CLX multicast group. Default is 239.0.0.1", "239.0.0.1");
	leaderData = moduleParams.addBoolParameter("Leader Data", "If checked, follow the optional leader payload (live deck, clock position and project of the leader)", false);
	requestResync = moduleParams.addTrigger("Request Resync", "Broadcast a request for senders to resend metadata and control state");

	isConnected = moduleParams.addBoolParameter("Is Connected", "Is the module listening for CLX data", false);
	isConnected->setControllableFeedbackOnly(true);
	connectionFeedbackRef = isConnected;

	for (int i = 1; i <= numDecks; ++i)
	{
		DeckValues* d = new DeckValues(i);
		decks.add(d);
		valuesCC.addChildControllableContainer(d);
	}

	for (auto letter : StringArray{ "A", "B", "C", "D", "E", "F" })
		upfaders.add(mixerCC.addFloatParameter("Upfader " + letter, "Fader level for deck " + letter, 0, 0, 1));
	crossfader = mixerCC.addFloatParameter("Crossfader", "Crossfader position", 0, 0, 1);
	activeDeck = mixerCC.addIntParameter("Active", "Active deck or focus status", 0, 0);
	appState = mixerCC.addStringParameter("App State", "Sender connection or session state", "");
	valuesCC.addChildControllableContainer(&mixerCC);

	lastEvent = eventCC.addStringParameter("Last Event", "Name of the last event received", "");
	lastEventDeck = eventCC.addIntParameter("Last Event Deck", "Deck of the last event received, 0 when not deck-specific", 0, 0, numDecks);
	eventReceived = eventCC.addTrigger("Event Received", "Triggered when an event is received");
	valuesCC.addChildControllableContainer(&eventCC);

	leaderLiveDeck = leaderCC.addIntParameter("Live Deck", "Deck that is live on the leader, 0 when nothing is live", 0, 0, numDecks);
	leaderPosition = leaderCC.addFloatParameter("Position", "Main clock position of the leader, in seconds", 0);
	leaderProject = leaderCC.addStringParameter("Project", "Name of the project loaded on the leader", "");
	leaderLatency = leaderCC.addFloatParameter("Latency", "One-way delay in milliseconds from the leader's egress timestamp, -1 when unknown or the clocks are not synchronised", -1, -1);

	setupSocket();
}

CLXModule::~CLXModule()
{
	signalThreadShouldExit();
	stopThread(1000);
	valuesCC.removeChildControllableContainer(&leaderCC);
}

void CLXModule::setupSocket()
{
	signalThreadShouldExit();
	stopThread(1000);

	{
		GenericScopedLock lock(udpLock);
		udp.reset();
	}

	isConnected->setValue(false);

	if (!enabled->boolValue()) return;

	std::unique_ptr<DatagramSocket> socket(new DatagramSocket(true));
	socket->setEnablePortReuse(true);

	if (!socket->bindToPort(port->intValue()))
	{
		setWarningMessage("Could not bind port " + port->stringValue());
		return;
	}

	if (multicastMode->boolValue() && !socket->joinMulticast(multicastAddress->stringValue()))
	{
		setWarningMessage("Could not join multicast group " + multicastAddress->stringValue());
		return;
	}

	clearWarning();

	{
		GenericScopedLock lock(udpLock);
		udp = std::move(socket);
	}

	NLOG(niceName, "Listening for CLX on port " << port->intValue() << (multicastMode->boolValue() ? " and multicast group " + multicastAddress->stringValue() : String()));
	isConnected->setValue(true);

	startThread();
	sendResyncRequest();
}

void CLXModule::sendResyncRequest()
{
	const uint8 packet = RESYNC;

	GenericScopedLock lock(udpLock);
	if (udp == nullptr) return;

	udp->write("255.255.255.255", port->intValue(), &packet, 1);
	if (multicastMode->boolValue()) udp->write(multicastAddress->stringValue(), port->intValue(), &packet, 1);

	outActivityTrigger->trigger();
	if (logOutgoingData->boolValue()) NLOG(niceName, "Sent resync request");
}

void CLXModule::updateLeaderContainer()
{
	bool isShown = valuesCC.controllableContainers.contains(&leaderCC);
	if (leaderData->boolValue() && !isShown) valuesCC.addChildControllableContainer(&leaderCC);
	else if (!leaderData->boolValue() && isShown) valuesCC.removeChildControllableContainer(&leaderCC);
}

void CLXModule::processPacket(const uint8* data, int numBytes)
{
	if (numBytes < 1) return;

	const uint8 type = data[0];
	if (type == WAVEFORM_REQUEST || type == RESYNC) return; // requests from other receivers
	if (type == BINARY && !leaderData->boolValue()) return; // waveform, beatgrid and cues are not supported

	var payload = clxUnpackMap((const char*)data + 1, (size_t)numBytes - 1);
	if (!payload.isObject()) return;

	inActivityTrigger->trigger();
	if (logIncomingData->boolValue()) NLOG(niceName, "Received packet type " << (int)type << " : " << JSON::toString(payload, true));

	switch (type)
	{
	case DECK: processDeck(payload); break;
	case META: processMeta(payload); break;
	case CONTROL: processControl(payload); break;
	case EVENT: processEvent(payload); break;
	case BINARY: processBinary(payload); break;
	default: break;
	}
}

CLXModule::DeckValues* CLXModule::getDeck(const var& data) const
{
	int deck = data.getProperty("Deck", 0);
	if (deck < 1 || deck > numDecks) return nullptr;
	return decks[deck - 1];
}

void CLXModule::processDeck(const var& data)
{
	DeckValues* d = getDeck(data);
	if (d == nullptr) return;

	clxSet(d->pitch, data, "Pitch");
	clxSet(d->position, data, "Position");
	if (data.hasProperty("Position2"))
	{
		double bars = data["Position2"];
		d->barPosition->setValue(bars);
		d->beatPosition->setValue(bars * 4);
	}
	clxSet(d->normalizedPosition, data, "NormalizedPosition");
	clxSet(d->bpm, data, "BPM");
	clxSet(d->length, data, "Length");
	clxSet(d->eqLow, data, "EQLow");
	clxSet(d->eqMid, data, "EQMid");
	clxSet(d->eqHigh, data, "EQHigh");

	int beat = data.getProperty("Beat", 0);
	if (beat >= 1 && beat <= 4) d->beat->setValue(beat);
}

void CLXModule::processMeta(const var& data)
{
	DeckValues* d = getDeck(data);
	if (d == nullptr) return;

	clxSet(d->title, data, "Title");
	clxSet(d->artist, data, "Artist");
	clxSet(d->album, data, "Album");
	clxSet(d->filePath, data, "FilePath");
}

void CLXModule::processControl(const var& data)
{
	const char* keys[] = { "UpfaderA", "UpfaderB", "UpfaderC", "UpfaderD", "UpfaderE", "UpfaderF" };
	for (int i = 0; i < upfaders.size(); ++i) clxSet(upfaders[i], data, keys[i]);

	clxSet(crossfader, data, "Crossfader");
	clxSet(activeDeck, data, "Active");
	clxSet(appState, data, "AppState");
}

void CLXModule::processEvent(const var& data)
{
	String eventName = data.getProperty("Event", "").toString();
	if (eventName.isEmpty()) return;

	int deck = data.getProperty("Deck", 0);

	if (DeckValues* d = getDeck(data))
	{
		if (eventName == "loop_enter") d->inLoop->setValue(true);
		else if (eventName == "loop_exit") d->inLoop->setValue(false);
	}

	lastEvent->setValue(eventName);
	lastEventDeck->setValue(jlimit(0, numDecks, deck));
	eventReceived->trigger();
}

void CLXModule::processBinary(const var& data)
{
	if (data.getProperty("Type", "").toString() != "leader") return;

	// The leader fields are carried in the envelope's Data blob, itself a MessagePack map.
	var leader = data;
	if (!leader.hasProperty("LiveDeck"))
	{
		MemoryBlock* block = data.getProperty("Data", var()).getBinaryData();
		if (block == nullptr) return;
		leader = clxUnpackMap((const char*)block->getData(), block->getSize());
		if (!leader.isObject()) return;
	}

	clxSet(leaderLiveDeck, leader, "LiveDeck");
	clxSet(leaderPosition, leader, "Position");
	clxSet(leaderProject, leader, "Project");

	double latency = -1;
	if (leader.hasProperty("Tx"))
	{
		int64 nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
		double delayMs = (nowNs - (int64)leader["Tx"]) / 1.0e6;
		if (delayMs >= 0 && delayMs <= 1000) latency = delayMs;
	}
	leaderLatency->setValue(latency);
}

void CLXModule::onContainerParameterChangedInternal(Parameter* p)
{
	Module::onContainerParameterChangedInternal(p);
	if (p == enabled) setupSocket();
}

void CLXModule::onControllableFeedbackUpdateInternal(ControllableContainer* cc, Controllable* c)
{
	Module::onControllableFeedbackUpdateInternal(cc, c);
	if (c == port || c == multicastMode || c == multicastAddress) setupSocket();
	else if (c == leaderData) updateLeaderContainer();
	else if (c == requestResync) sendResyncRequest();
}

void CLXModule::run()
{
	HeapBlock<uint8> buffer(maxPacketSize);

	while (!threadShouldExit())
	{
		// The socket is only replaced after this thread has been stopped.
		DatagramSocket* socket = udp.get();
		if (socket == nullptr) return;

		int ready = socket->waitUntilReady(true, 100);
		if (ready < 0)
		{
			wait(100);
			continue;
		}
		if (ready == 0) continue;

		// Drain everything queued: deck packets alone arrive at 60Hz or more per deck.
		while (!threadShouldExit())
		{
			int numBytes = socket->read(buffer, maxPacketSize, false);
			if (numBytes <= 0) break;
			processPacket(buffer, numBytes);
		}
	}
}
