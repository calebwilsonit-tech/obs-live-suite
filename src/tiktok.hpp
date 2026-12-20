#pragma once
// TikTok webcast client: the requests TikTok LIVE Studio sends to run a LIVE
// (create the room, keep it alive, end it), using the logged-in session
// cookies and nothing else. Ported from tiktok-live-studio-linux (MIT).

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <functional>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

namespace tt {

struct Cookie {
	QString name;
	QString value;
};

enum RoomStatus { RoomDefault = 0, RoomPrepare = 1, RoomLiving = 2, RoomPause = 3, RoomFinish = 4 };

constexpr int PingRoomHasFinished = 30003;
constexpr int PingRoomIsLiving = 4003150;
constexpr int PingRoomFinishedByOtherDevice = 0x1c9cf39;
constexpr int CreateNotLoggedIn = 20003;
constexpr int CreateNoLiveAuth = 20800;

struct ApiError : std::runtime_error {
	using std::runtime_error::runtime_error;
	int statusCode = 0;
};

struct Account {
	QString userId, username, nickname;
};

struct Push {
	QString server, key;
};

struct Room {
	QString roomId, pingRoomId, streamId, title, ownerHandle;
	Push push;
	bool valid() const { return !pingRoomId.isEmpty() && !push.server.isEmpty(); }
};

struct Topic {
	QString id, title;
};

using Params = std::vector<std::pair<QString, QString>>;

class Api {
public:
	std::vector<Cookie> cookies;
	QString webcastBase = QStringLiteral("https://webcast.tiktokv.com");
	std::function<void(const QString &)> log = [](const QString &) {};

	bool hasSession() const;
	QString idc() const;
	QString region() const;
	std::vector<QString> candidateHosts(const QString &override_) const;

	QJsonObject request(const char *method, const QString &path, const Params &params = {}, const Params *form = nullptr,
			    const QString &base = {}, bool common = true);
	// Same request, raw body back (for protobuf endpoints). Throws on network
	// errors and non-2xx answers.
	QByteArray requestRaw(const char *method, const QString &path, const Params &params = {},
			      const Params *form = nullptr, const QString &base = {}, bool common = true,
			      const QJsonObject *json = nullptr);
	// POST with a JSON body, the way LIVE Studio sends chat and moderation.
	QJsonObject postJson(const QString &path, const QJsonObject &body);

	Account accountInfo();
	// Picks the regional host that accepts this session. Returns create_info.
	QJsonObject detectWebcastHost(const QString &override_);
	QJsonObject createInfo(const QString &base = {});
	QJsonObject hashtags();
	QJsonObject studioPermission();
	Room createRoom(const QString &title, const QString &topicId, bool vertical);
	int ping(int status, const Room &room);

private:
	void check(const QJsonObject &body);
	std::mutex selfMu_;
	QString selfId_;

public:
	// Chat and moderation in our own LIVE room (roomId = Room::roomId), as
	// LIVE Studio sends them. Each throws ApiError (with statusCode) when
	// TikTok refuses. TikTok gives hosts no way to delete a comment.
	void sendChat(const QString &roomId, const QString &text);
	// seconds: 5, 30, 60, 300 in the official app; 0 = for the rest of the LIVE.
	void mute(const QString &roomId, const QString &userId, int seconds);
	void unmute(const QString &roomId, const QString &userId);
	// Blocks the viewer from this LIVE (LIVE Studio calls it kick).
	void block(const QString &roomId, const QString &userId);
	void unblock(const QString &roomId, const QString &userId);
	void setModerator(const QString &roomId, const QString &userId, bool on);
	// Our own user id (asked once, then cached until forgetSelf()).
	QString selfId();
	void forgetSelf()
	{
		std::lock_guard lk(selfMu_);
		selfId_.clear();
	}
};

void setQuietThisThread(bool quiet);
QString apiMessage(const QJsonObject &body);
std::vector<Topic> extractTopics(const QJsonObject &body);
QString maskKey(const QString &key);

} // namespace tt
