#pragma once
// Chat/alerts HUD: a local HTTP server for the stream overlays (Server-Sent
// Events at /stream_events), fed by Twitch IRC, YouTube live chat and the
// TikTok LIVE's own chat while the TikTok dock is LIVE.
//
// Event payloads (JSON):
//   {kind:"chat",  platform, user, text}
//   {kind:"alert", platform, type: follow|sub|gift|share, label, user}
//   {kind:"hud",   latest_follow?, latest_sub?, goal_cur?, goal_max?}
//   {kind:"tiktok_stats", viewers, likes, follows, shares, diamonds, top_gifter, top_gifter_diamonds}

#include "tiktok.hpp"

#include <QJsonObject>
#include <QObject>
#include <QString>

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <thread>
#include <vector>

class QTcpServer;
class QTcpSocket;
class QSslSocket;
class QTimer;
class QNetworkAccessManager;

class Hud {
public:
	explicit Hud(tt::Api &api);
	~Hud();

	struct Accounts {
		QString twitch, youtube, tiktok;
	};

	void start(int port, const Accounts &accounts);
	void stop();
	int port() const { return port_; }

	// The goal bar counts follows and/or subs from every platform by itself.
	struct Goal {
		int cur = 0, max = 50;
		QString counts = "follows+subs"; // follows+subs | follows | subs
		QString latestFollow, latestSub;
	};
	void setGoal(const Goal &goal);
	Goal goal();
	// Runs on whatever thread counted the event; keep it short.
	std::function<void(const Goal &)> onGoalChanged = [](const Goal &) {};

	// Every event also goes to listeners (the chat dock), on whatever thread
	// produced it. Thread-safe.
	using Listener = std::function<void(const QJsonObject &)>;
	void addListener(Listener l);

	// Thread-safe.
	void broadcast(const QJsonObject &event);
	// Starts/stops the TikTok chat poller. Thread-safe, call from the UI.
	void setTikTokRoom(const QString &roomId, const QString &handle);
	// The TikTok room whose chat is being read (our own LIVE), or empty.
	QString tiktokRoom()
	{
		std::lock_guard lk(mu_);
		return ttRoom_;
	}
	// The YouTube live video whose chat is being read, or empty.
	QString youtubeVideo()
	{
		std::lock_guard lk(mu_);
		return ytVideo_;
	}

private:
	void onConnection();
	void handle(QTcpSocket *s);
	void sendOverlay(QTcpSocket *s, const QString &name);
	QJsonObject snapshot();
	QJsonObject hudEvent(); // caller holds mu_
	void countForGoal(const QJsonObject &event);
	Goal goal_;
	void setStatus(const QString &platform, const QString &state, bool live);

	void twitchConnect();
	void twitchLine(const QString &line);

	void youtubeCheck();
	void youtubeOpenChat(const QString &videoId);
	void youtubePoll();
	void youtubeWait(const QString &why);

	void tiktokRun(QString roomId);

	tt::Api &api_;
	QObject *ctx_ = nullptr; // lives on the UI thread; parent of all Qt objects here
	QTcpServer *server_ = nullptr;
	QList<QTcpSocket *> sse_;
	QTimer *keepalive_ = nullptr;
	int port_ = 0;
	Accounts acc_;

	std::mutex mu_;
	std::vector<Listener> listeners_;
	std::deque<QJsonObject> recentChat_;
	QJsonObject status_;

	QSslSocket *twitch_ = nullptr;
	QByteArray twitchBuf_;
	bool twitchJoined_ = false;
	QTimer *twitchRetry_ = nullptr;

	QNetworkAccessManager *net_ = nullptr;
	QTimer *ytTimer_ = nullptr;
	QString ytKey_, ytVersion_, ytContinuation_, ytVideo_;
	bool ytFirstBatch_ = true;

	std::thread ttThread_;
	std::atomic<bool> ttStop_{false};
	QString ttRoom_;
};
