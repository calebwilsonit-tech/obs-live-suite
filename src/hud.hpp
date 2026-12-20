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
#include <mutex>
#include <thread>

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

	// Thread-safe.
	void broadcast(const QJsonObject &event);
	// Starts/stops the TikTok chat poller. Thread-safe, call from the UI.
	void setTikTokRoom(const QString &roomId, const QString &handle);

private:
	void onConnection();
	void handle(QTcpSocket *s);
	void sendOverlay(QTcpSocket *s, const QString &name);
	QJsonObject snapshot();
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
	std::deque<QJsonObject> recentChat_;
	QJsonObject status_;

	QSslSocket *twitch_ = nullptr;
	QByteArray twitchBuf_;
	bool twitchJoined_ = false;
	QTimer *twitchRetry_ = nullptr;

	QNetworkAccessManager *net_ = nullptr;
	QTimer *ytTimer_ = nullptr;
	QString ytKey_, ytVersion_, ytContinuation_;
	bool ytFirstBatch_ = true;

	std::thread ttThread_;
	std::atomic<bool> ttStop_{false};
	QString ttRoom_;
};
