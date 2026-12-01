/*
  ==============================================================================

	CLXModule.h
	Created: 30 Nov 2026
	Author:  medcelerate

	Receives CLX DJ deck state over UDP (unicast, broadcast or multicast).
	Packets are [1-byte type][MessagePack map]. Binary payloads (waveform,
	beatgrid, cues) are ignored; the optional "leader" payload can be enabled.

  ==============================================================================
*/

#pragma once

class CLXModule :
	public Module,
	public Thread
{
public:
	CLXModule();
	~CLXModule();

	enum PacketType
	{
		CONTROL = 0x00,
		DECK = 0x01,
		META = 0x02,
		WAVEFORM_REQUEST = 0x03,
		EVENT = 0x04,
		BINARY = 0x05,
		RESYNC = 0x09
	};

	static constexpr int defaultPort = 3650;
	static constexpr int numDecks = 6;
	static constexpr int maxPacketSize = 65535;

	IntParameter* port;
	BoolParameter* multicastMode;
	StringParameter* multicastAddress;
	BoolParameter* leaderData;
	Trigger* requestResync;
	BoolParameter* isConnected;

	class DeckValues :
		public ControllableContainer
	{
	public:
		DeckValues(int deckNumber);

		FloatParameter* pitch;
		FloatParameter* position;
		FloatParameter* beatPosition;
		FloatParameter* barPosition;
		FloatParameter* normalizedPosition;
		FloatParameter* bpm;
		FloatParameter* length;
		FloatParameter* eqLow;
		FloatParameter* eqMid;
		FloatParameter* eqHigh;
		IntParameter* beat;
		BoolParameter* inLoop;
		StringParameter* title;
		StringParameter* artist;
		StringParameter* album;
		StringParameter* filePath;
	};

	OwnedArray<DeckValues> decks;

	ControllableContainer mixerCC;
	Array<FloatParameter*> upfaders;
	FloatParameter* crossfader;
	IntParameter* activeDeck;
	StringParameter* appState;

	ControllableContainer eventCC;
	StringParameter* lastEvent;
	IntParameter* lastEventDeck;
	Trigger* eventReceived;

	ControllableContainer leaderCC;
	IntParameter* leaderLiveDeck;
	FloatParameter* leaderPosition;
	StringParameter* leaderProject;
	FloatParameter* leaderLatency;

	std::unique_ptr<DatagramSocket> udp;
	SpinLock udpLock;

	void setupSocket();
	void sendResyncRequest();
	void updateLeaderContainer();

	void processPacket(const uint8* data, int numBytes);
	void processDeck(const var& data);
	void processMeta(const var& data);
	void processControl(const var& data);
	void processEvent(const var& data);
	void processBinary(const var& data);

	DeckValues* getDeck(const var& data) const;

	void onContainerParameterChangedInternal(Parameter* p) override;
	void onControllableFeedbackUpdateInternal(ControllableContainer* cc, Controllable* c) override;

	void run() override;

	static CLXModule* create() { return new CLXModule(); }
	virtual String getDefaultTypeString() const override { return "CLX"; }
};
