/*
  ==============================================================================

	StreamDeckTransport.cpp

  ==============================================================================
*/

#include "Module/ModuleIncludes.h"

#if JUCE_MAC || JUCE_LINUX
#include <sys/socket.h>
#endif

StreamDeckHidTransport::StreamDeckHidTransport(hid_device* device) :
	device(device)
{
	hid_set_nonblocking(device, 1);
}

StreamDeckHidTransport::~StreamDeckHidTransport()
{
	hid_close(device);
}

void StreamDeckHidTransport::write(const uint8_t* data, int length)
{
	hid_write(device, data, length);
}

void StreamDeckHidTransport::sendFeatureReport(const uint8_t* data, int length)
{
	hid_send_feature_report(device, data, length);
}

int StreamDeckHidTransport::read(uint8_t* data, int maxLength)
{
	return jmax(0, hid_read(device, data, maxLength));
}


static const uint8 dockMagic[4] = { 0x43, 0x93, 0x8A, 0x41 };
static const int dockHeaderLength = 16;
static const uint32 dockMaxPayload = 65536; // input reports are at most 1024 bytes
static const uint32 dockTimeoutMs = 5000;
static const size_t dockMaxOutgoing = 1024 * 1024; // several full repaints
static const uint32 dockReconnectIntervalMs = 1000; // a replugged deck or rebooted dock is back within seconds, a lookup is one short LAN connection

StreamDeckDockTransport::StreamDeckDockTransport(const String& host, int port) :
	host(host),
	port(port),
	connected(false)
{
}

StreamDeckDockTransport::~StreamDeckDockTransport()
{
	disconnect();
}

void StreamDeckDockTransport::write(const uint8_t* data, int length)
{
	if (connected) sendMessage(FLAG_VERBATIM, OP_WRITE, 0, data, length);
}

void StreamDeckDockTransport::sendFeatureReport(const uint8_t* data, int length)
{
	if (connected) sendMessage(FLAG_VERBATIM, OP_SEND_FEATURE, 0, data, length);
}

void StreamDeckDockTransport::sendMessage(int flags, int op, uint32 messageId, const uint8_t* payload, int length)
{
	MemoryOutputStream m((size_t)(dockHeaderLength + length));
	m.write(dockMagic, 4);
	m.writeShort((short)flags);
	m.writeByte((char)op);
	m.writeByte(0);
	m.writeInt((int)messageId);
	m.writeInt(length);
	m.write(payload, (size_t)length);

	// Images are written from the message thread while the read thread acks keep-alives,
	// so whole messages are queued under one lock or they would interleave
	const ScopedLock lock(socketLock);
	if (socket == nullptr || sendFailed) return;

	if (outgoing.getSize() + m.getDataSize() > dockMaxOutgoing)
	{
		sendFailed = true;
		return;
	}

	if (outgoing.isEmpty()) lastSendTime = Time::getMillisecondCounter();
	outgoing.append(m.getData(), m.getDataSize());
	flushOutgoing();
}

// Sends what the socket accepts without waiting, read() retries the rest. Call with socketLock held
void StreamDeckDockTransport::flushOutgoing()
{
	while (!outgoing.isEmpty())
	{
#if JUCE_LINUX
		// Same as SO_NOSIGPIPE below, StreamingSocket::write can't pass the flag
		const int sent = (int)::send(socket->getRawSocketHandle(), outgoing.getData(), outgoing.getSize(), MSG_NOSIGNAL);
#else
		const int sent = socket->write(outgoing.getData(), (int)outgoing.getSize());
#endif
		if (sent <= 0) break; // read() left the socket non-blocking, so usually just a full buffer

		outgoing.removeSection(0, (size_t)sent);
		lastSendTime = Time::getMillisecondCounter();
	}

	if (!outgoing.isEmpty() && Time::getMillisecondCounter() - lastSendTime > dockTimeoutMs) sendFailed = true;
}

// Asks the dock which port its deck is on. Blocking, at most ~1 s. Returns 0 if there's no deck or no answer
int StreamDeckDockTransport::lookupChildPort()
{
	StreamingSocket s;
	if (!s.connect(host, port, 400)) return 0;

	const uint8 query[] = { 0x03, 0x1C };
	MemoryOutputStream m;
	m.write(dockMagic, 4);
	m.writeShort(0);
	m.writeByte((char)OP_GET_FEATURE);
	m.writeByte(0);
	m.writeInt(0);
	m.writeInt(sizeof(query));
	m.write(query, sizeof(query));
#if JUCE_MAC
	int noSigPipe = 1;
	setsockopt(s.getRawSocketHandle(), SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, sizeof(noSigPipe));
	const int sent = s.write(m.getData(), (int)m.getDataSize());
#elif JUCE_LINUX
	const int sent = (int)::send(s.getRawSocketHandle(), m.getData(), m.getDataSize(), MSG_NOSIGNAL);
#else
	const int sent = s.write(m.getData(), (int)m.getDataSize());
#endif
	if (sent != (int)m.getDataSize()) return 0;

	MemoryBlock in;
	const uint32 deadline = Time::getMillisecondCounter() + 600;
	while (Time::getMillisecondCounter() < deadline)
	{
		if (s.waitUntilReady(true, 50) != 1) continue;
		uint8 buffer[4096];
		int numRead = s.read(buffer, sizeof(buffer), false);
		if (numRead <= 0) return 0;
		in.append(buffer, (size_t)numRead);

		// The dock sends a keep-alive first, skip whole messages until the 01 0B answer
		while (in.getSize() >= (size_t)dockHeaderLength)
		{
			const uint8* b = (const uint8*)in.getData();
			const uint32 length = ByteOrder::littleEndianInt(b + 12);
			if (memcmp(b, dockMagic, 4) != 0 || length > dockMaxPayload) return 0;
			if (in.getSize() < dockHeaderLength + length) break;

			const uint8* p = b + dockHeaderLength;
			if (length >= 128 && p[0] == 0x01 && p[1] == 0x0B) return p[4] == 0x02 ? (int)ByteOrder::littleEndianShort(p + 126) : 0;
			in.removeSection(0, dockHeaderLength + length);
		}
	}
	return 0;
}

// Called from the deck's read thread only, which is the only thread that replaces the socket
bool StreamDeckDockTransport::reconnectIfNeeded()
{
	if (socket != nullptr) return true;

	uint32 now = Time::getMillisecondCounter();
	if (lastConnectAttempt != 0 && now - lastConnectAttempt < dockReconnectIntervalMs) return false;
	lastConnectAttempt = now;

	// Lookup and connect must stay well under the stopThread timeout
	int p = lookupChildPort();
	if (p != childPort)
	{
		if (p == 0) NLOGWARNING("Stream Deck", "Network Dock " << host << " has no Stream Deck plugged in, or doesn't answer");
		else NLOG("Stream Deck", "Network Dock " << host << " has its Stream Deck on port " << p);
		childPort = p;
	}
	if (p == 0) return false;

	std::unique_ptr<StreamingSocket> s(new StreamingSocket());
	if (!s->connect(host, p, 400)) return false;

#if JUCE_MAC
	// A write to a dock that just went away would otherwise kill the app with SIGPIPE
	int noSigPipe = 1;
	setsockopt(s->getRawSocketHandle(), SOL_SOCKET, SO_NOSIGPIPE, &noSigPipe, sizeof(noSigPipe));
#endif

	received.reset();
	lastReceiveTime = now;

	const ScopedLock lock(socketLock);
	socket = std::move(s);
	outgoing.reset();
	sendFailed = false;
	return true;
}

void StreamDeckDockTransport::disconnect()
{
	if (connected) NLOG("Stream Deck", "Network Dock " << host << " disconnected");
	connected = false;

	const ScopedLock lock(socketLock);
	socket.reset();
}

int StreamDeckDockTransport::read(uint8_t* data, int maxLength)
{
	if (!reconnectIfNeeded()) return 0;

	{
		const ScopedLock lock(socketLock);
		flushOutgoing();
	}

	if (sendFailed)
	{
		NLOGWARNING("Stream Deck", "Network Dock " << host << " is not accepting data");
		disconnect();
		return 0;
	}

	uint8 buffer[4096];
	while (socket->waitUntilReady(true, 0) == 1)
	{
		int numRead = socket->read(buffer, sizeof(buffer), false);
		if (numRead <= 0)
		{
			disconnect();
			return 0;
		}

		received.append(buffer, (size_t)numRead);
		lastReceiveTime = Time::getMillisecondCounter();
	}

	if (Time::getMillisecondCounter() - lastReceiveTime > dockTimeoutMs)
	{
		disconnect();
		return 0;
	}

	while (received.getSize() >= (size_t)dockHeaderLength)
	{
		const uint8* b = (const uint8*)received.getData();

		// Resync on the magic if we ever land mid-message
		if (memcmp(b, dockMagic, 4) != 0)
		{
			size_t skip = 1;
			while (skip + 4 <= received.getSize() && memcmp(b + skip, dockMagic, 4) != 0) skip++;
			received.removeSection(0, skip);
			continue;
		}

		const uint32 length = ByteOrder::littleEndianInt(b + 12);
		if (length > dockMaxPayload)
		{
			NLOGWARNING("Stream Deck", "Network Dock " << host << " sent an invalid message");
			disconnect();
			return 0;
		}

		if (received.getSize() < dockHeaderLength + length) break;

		const int op = b[6];
		const uint32 messageId = ByteOrder::littleEndianInt(b + 8);
		const uint8* payload = b + dockHeaderLength;
		int result = 0;

		if (length > 5 && payload[0] == 0x01 && payload[1] == 0x0A)
		{
			uint8 ack[32] = { 0x03, 0x1A, payload[5] };
			sendMessage(FLAG_ACK, op, messageId, ack, sizeof(ack));
			if (!connected) NLOG("Stream Deck", "Network Dock " << host << " connected");
			connected = true;
		}
		else if (length > 0 && payload[0] == 0x01)
		{
			result = jmin((int)length, maxLength);
			memcpy(data, payload, (size_t)result);
		}

		received.removeSection(0, dockHeaderLength + length);
		if (result > 0) return result;
	}

	return 0;
}
