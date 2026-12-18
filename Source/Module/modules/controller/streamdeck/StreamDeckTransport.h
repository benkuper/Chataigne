/*
  ==============================================================================

	StreamDeckTransport.h
	How HID reports reach a Stream Deck: over USB (hidapi), or over the
	network through an Elgato Network Dock (TCP)

  ==============================================================================
*/

#pragma once

#include "hidapi.h"

class StreamDeckTransport
{
public:
	virtual ~StreamDeckTransport() {}

	// Data starts with the report id, like hidapi
	virtual void write(const uint8_t* data, int length) = 0;
	virtual void sendFeatureReport(const uint8_t* data, int length) = 0;

	// Non-blocking, returns the length of one input report or 0
	virtual int read(uint8_t* data, int maxLength) = 0;

	virtual bool isNetwork() const { return false; }
};

class StreamDeckHidTransport :
	public StreamDeckTransport
{
public:
	StreamDeckHidTransport(hid_device* device);
	~StreamDeckHidTransport();

	hid_device* device;

	void write(const uint8_t* data, int length) override;
	void sendFeatureReport(const uint8_t* data, int length) override;
	int read(uint8_t* data, int maxLength) override;
};

/*
	Elgato doesn't document the Network Dock protocol. This follows the open-source
	implementation in Julusian/node-elgato-stream-deck (packages/tcp).

	The dock itself listens on TCP 5343. The deck plugged into it gets its own port
	(20001 on a dock with firmware 1.01.013): get feature report 03 1C on 5343 answers
	with a 01 0B message, status at byte 4 (2 = deck present), port u16 LE at byte 126.
	Each message is a 16-byte little-endian header, then the payload:
	  0-3   magic 43 93 8A 41
	  4-5   flags (0x8000 payload is for/from the deck plugged into the dock, 0x0200 ack)
	  6     operation (0 write output report, 1 send feature report, 2 get feature report)
	  7     unused, 0
	  8-11  message id
	  12-15 payload length
	The payload is the raw HID report, report id first.

	The dock sends a keep-alive (payload 01 0A, connection number at byte 5) every few
	seconds and expects an ack. We only consider the dock connected after the first one,
	and reconnect when nothing arrives for 5 seconds.
*/
class StreamDeckDockTransport :
	public StreamDeckTransport
{
public:
	StreamDeckDockTransport(const String& host, int port = 5343);
	~StreamDeckDockTransport();

	String host;
	int port;

	void write(const uint8_t* data, int length) override;
	void sendFeatureReport(const uint8_t* data, int length) override;
	int read(uint8_t* data, int maxLength) override;

	bool isNetwork() const override { return true; }

	std::atomic<bool> connected;

private:
	enum Flags { FLAG_VERBATIM = 0x8000, FLAG_ACK = 0x0200 };
	enum Op { OP_WRITE = 0, OP_SEND_FEATURE = 1, OP_GET_FEATURE = 2 };

	std::unique_ptr<StreamingSocket> socket;
	std::atomic<bool> sendFailed { false }; // the read thread disconnects when it sees this
	CriticalSection socketLock;
	MemoryBlock received;
	MemoryBlock outgoing;
	uint32 lastSendTime = 0;
	uint32 lastReceiveTime = 0;
	uint32 lastConnectAttempt = 0;
	int childPort = -1; // last port the dock gave for its deck, 0 when none is plugged in

	void sendMessage(int flags, int op, uint32 messageId, const uint8_t* payload, int length);
	void flushOutgoing();
	int lookupChildPort();
	bool reconnectIfNeeded();
	void disconnect();
};
