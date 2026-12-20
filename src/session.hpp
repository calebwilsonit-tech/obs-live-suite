#pragma once
// One TikTok LIVE from create to finish, streamed from the Aitum Vertical
// Canvas: create the room, put its server and key on the canvas's first
// stream output, start the canvas stream, ping every 5 s, finish on stop.

#include "tiktok.hpp"

#include <QString>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <thread>

class LiveSession {
public:
	enum class State { Idle, Creating, Preparing, Live, Ending, Ended, Error };

	struct Snapshot {
		State state = State::Idle;
		QString error;
		qint64 startedAtMs = 0;
		tt::Room room;
	};

	explicit LiveSession(tt::Api &api) : api_(api) {}
	~LiveSession();

	// Both callbacks run on the session's worker thread.
	std::function<void()> onChange = [] {};
	std::function<void(const QString &)> log = [](const QString &) {};

	bool busy() const;
	Snapshot snapshot() const;
	void goLive(const QString &title, const QString &topicId, bool vertical);
	void endLive();
	// Ends any LIVE and waits for TikTok to be told (OBS shutting down).
	void shutdown();

	static const char *stateName(State s);

private:
	void run(QString title, QString topicId, bool vertical);
	void set(State s, const QString &error = {});
	bool waitStop(int ms);
	void finishRoom();

	tt::Api &api_;
	mutable std::mutex mu_;
	std::condition_variable cv_;
	std::thread worker_;
	bool stop_ = false;
	Snapshot snap_;
};

// Aitum Vertical Canvas vendor requests through obs-websocket, in process.
namespace vcanvas {
struct Status {
	bool ok = false, streaming = false;
	QString error;
};
Status status();
bool call(const char *requestType, const QJsonObject &data = {}, QString *error = nullptr);
} // namespace vcanvas
