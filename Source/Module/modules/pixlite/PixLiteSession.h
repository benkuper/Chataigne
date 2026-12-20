#pragma once
#include "PixLiteProtocol.h"

namespace PixLite
{
enum Cue { Read, Scene, Playlist, Pause, Resume, Next, Live, Blank, Freeze };

inline bool validFile(const String& name, const String& suffix)
{
	if (!name.endsWith(suffix) || name.length() <= suffix.length() || name.length() > 63
		|| name.containsAnyOf("\\/:*?\"<>|")) return false;
	for (auto c : name) if (c < 32 || c > 126) return false;
	return true;
}

inline bool playable(const var& files, const String& file)
{
	if (!files.isArray() || files.size() > 4096) return false;
	for (const auto& entry : *files.getArray())
		if (entry["file"].toString() == file && entry["attr"].toString().startsWithChar('v')) return true;
	return false;
}

inline bool validStatus(const var& status)
{
	const auto mode = status["mode"].toString();
	return (mode == "live" || mode == "playback" || mode == "record" || mode == "testData")
		&& (!status.hasProperty("params") || status["params"].isObject())
		&& (!status.hasProperty("state") || status["state"].isObject());
}

inline String command(Cue cue, const String& file, const var& status)
{
	const auto mode = status["mode"].toString();
	if (mode != "live" && mode != "playback") return {};
	if (cue == Live) return R"({"req":"modeLive","id":5,"params":{"fadeMs":0}})";
	if (cue == Scene || cue == Playlist)
		return String(R"({"req":"modePlayback","id":5,"params":{"op":"File","file":)") +
			JSON::toString(var(file), true) + R"(,"cnt":0,"fadeMs":0}})";
	if (cue == Blank || cue == Freeze)
		return String(R"({"req":"modePlayback","id":5,"params":{"op":")") +
			(cue == Blank ? "Blank" : "Freeze") + R"(","durMs":0,"fadeMs":0}})";

	const auto params = status["params"], state = status["state"];
	if (mode != "playback" || params["op"].toString() != "File" || state.hasProperty("err")) return {};
	if (cue == Next)
	{
		if (!validFile(params["file"].toString(), ".pl") || !state["item"].isInt() || int(state["item"]) < 0) return {};
	}
	else if ((cue != Pause && cue != Resume) || !state["paus"].isBool() || bool(state["paus"]) != (cue == Resume)) return {};
	return String(R"({"req":"playbackCtrl","id":5,"params":{"op":")") +
		(cue == Next ? "Nxt" : cue == Pause ? "Paus" : "Play") + R"(","fadeMs":0}})";
}

// One explicit trigger, one connection, at most one output request.
struct Session final : private SimpleWebSocketClientBase::Listener
{
	Cue cue;
	String file;
	Snapshot sample;
	enum Outcome { NotSent, Unknown, Rejected, Acknowledged };
	Outcome outcome = NotSent;
	bool success = false;
	std::atomic<bool> done { false };

	Session(const String& path, Cue action, String name, double triggered) : cue(action), file(name), cueDeadline(triggered + 1800)
	{
		socket.addWebSocketListener(this);
		socket.start(path, 2);
	}

	bool expired() const { return Time::getMillisecondCounterHiRes() >= deadline.load(); }

	void cancel()
	{
		const ScopedLock lock(gate);
		done = true;
	}

	// The host initialises its socket on the network thread. Never stop it mid-setup.
	static void retire(std::unique_ptr<Session> old)
	{
		if (!old) return;
		old->cancel();
		if (old->opened)
		{
			auto* client = old->socket.ws.get();
			// Give the peer a bounded opportunity to complete the close handshake.
			asio::post(*client->io_service, [client, connection = old->socket.connection] {
				auto timer = std::make_shared<asio::steady_timer>(*client->io_service, std::chrono::milliseconds(250));
				timer->async_wait([client, timer](const SimpleWeb::error_code&) { client->stop(); });
				connection->send_close(1000);
			});
		}
		static ThreadPool cleanup(1);
		std::function<ThreadPoolJob::JobStatus()> join = [s = std::shared_ptr<Session>(std::move(old))] {
			return s->socket.waitForThreadToExit(10) ? ThreadPoolJob::jobHasFinished : ThreadPoolJob::jobNeedsRunningAgain;
		};
		cleanup.addJob(std::move(join));
	}

	~Session() override
	{
		// A host shutdown may discard a queued cleanup job before the handshake ends.
		socket.waitForThreadToExit(-1);
		socket.removeWebSocketListener(this);
		socket.connection.reset();
	}

private:
	const double cueDeadline;
	SimpleWebSocketClient socket;
	CriticalSection gate;
	std::atomic<bool> opened { false };
	std::atomic<double> deadline { Time::getMillisecondCounterHiRes() + 1800 };
	int id = 0;
	String expected;

	void send(int number, const String& request, const String& payload)
	{
		if (done || expired() || (number == 5 && Time::getMillisecondCounterHiRes() >= cueDeadline))
		{
			done = true;
			return;
		}
		id = number;
		expected = request;
		if (id == 5) outcome = Unknown;
		deadline = Time::getMillisecondCounterHiRes() + 1800;
		socket.send(payload);
	}

	void connectionOpened() override
	{
		const ScopedLock lock(gate);
		opened = true;
		if (done || expired()) { done = true; socket.ws->stop(); return; }
		send(1, "version", R"({"req":"version","id":1})");
	}

	void connectionClosed(int, const String&) override { cancel(); socket.ws->stop(); }
	void connectionError(int, const String&) override { cancel(); }
	void dataReceived(const MemoryBlock&) override { cancel(); }

	void messageReceived(const String& message) override
	{
		if (done) return;
		const auto data = bounded(message) ? JSON::parse(message) : var();
		const ScopedLock lock(gate);
		if (done || expired()) { done = true; return; }
		if (data["notify"].toString() == "statusChange" && !data.hasProperty("resp")
			&& !data.hasProperty("id") && !data.hasProperty("err")) return;
		if (!data["id"].isInt() || int(data["id"]) != id || data["resp"].toString() != expected
			|| data.hasProperty("notify")) { done = true; return; }
		if (data.hasProperty("err"))
		{
			if (id == 5 && !data.hasProperty("result") && data["err"]["code"].isInt()
				&& data["err"]["msg"].isString()) outcome = Rejected;
			done = true;
			return;
		}
		const auto result = data["result"];
		if ((id <= 3 && !sample.accept(data, id)) || (id == 2 && !validStatus(result["status"]))) { done = true; return; }
		switch (id)
		{
		case 1:
			if (cue == Scene || cue == Playlist)
			{
				const String suffix = cue == Scene ? ".scn" : ".pl";
				if (!file.endsWith(suffix)) file += suffix;
				if (!validFile(file, suffix)) { done = true; return; }
				send(4, "fileList", R"({"req":"fileList","id":4,"params":{"pattern":["*.scn","*.pl"]}})");
				return;
			}
			break;
		case 4:
			if (!playable(result["files"], file)) { done = true; return; }
			break;
		case 2:
			if (cue == Read)
				send(3, "statisticRead", R"({"req":"statisticRead","id":3,"params":{"path":["dev.temp.current","dev.cpu"]}})");
			else
			{
				const auto payload = command(cue, file, result["status"]);
				if (payload.isEmpty()) { done = true; return; }
				send(5, cue == Live ? "modeLive" : cue >= Pause && cue <= Next ? "playbackCtrl" : "modePlayback", payload);
			}
			return;
		case 5:
			if (expected == "playbackCtrl" ? data.hasProperty("result") : !validStatus(result["status"])) { done = true; return; }
			outcome = Acknowledged;
			send(6, "statusRead", R"({"req":"statusRead","id":6,"params":{"path":[""]}})");
			return;
		case 6:
			if (!validStatus(result["status"])) { done = true; return; }
			sample.mode = result["status"]["mode"].toString();
			[[fallthrough]];
		case 3:
			success = true;
			done = true;
			return;
		}
		send(2, "statusRead", R"({"req":"statusRead","id":2,"params":{"path":[""]}})");
	}
};
}
