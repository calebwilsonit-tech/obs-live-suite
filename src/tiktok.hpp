#pragma once
// TikTok webcast client: the requests TikTok LIVE Studio sends to run a LIVE
// (create the room, keep it alive, end it), using the logged-in session
// cookies and nothing else. Ported from tiktok-live-studio-linux (MIT).

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <functional>
#include <map>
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
			      const Params *form = nullptr, const QString &base = {}, bool common = true);

	Account accountInfo();
	// Picks the regional host that accepts this session. Returns create_info.
	QJsonObject detectWebcastHost(const QString &override_);
	QJsonObject createInfo(const QString &base = {});
	QJsonObject hashtags();
	QJsonObject studioPermission();
	Room createRoom(const QString &title, const QString &topicId, bool vertical);
	int ping(int status, const Room &room);
	// Posts a comment in a LIVE room as the logged-in account. Throws
	// ApiError (with statusCode) when TikTok refuses it.
	void sendChat(const QString &roomId, const QString &text);
};

void setQuietThisThread(bool quiet);
QString apiMessage(const QJsonObject &body);
std::vector<Topic> extractTopics(const QJsonObject &body);
QString maskKey(const QString &key);

} // namespace tt
