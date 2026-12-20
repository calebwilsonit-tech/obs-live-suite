#pragma once
// YouTube account for chatting and moderating from OBS: Google's device-code
// login ("TVs and Limited Input devices" OAuth client, scope youtube), then
// YouTube Data API calls on the live chat of the stream the HUD found.
// Blocking: call from worker threads.
//
// Quota (10,000 units/day by default): send 50, delete 50 + 5 to look the
// message up, timeout/ban 200, add moderator 50, viewer count 1.

#include <QJsonObject>
#include <QMap>
#include <QString>

#include <functional>
#include <mutex>

class YouTubeApi {
public:
	struct DeviceCode {
		QString deviceCode, userCode, verificationUrl, error;
		int interval = 5, expiresIn = 0;
	};
	enum class Poll { Pending, Done, Expired, Denied, Error };
	struct Result {
		bool ok = false;
		QString error;
	};

	QJsonObject save() const;
	void load(const QJsonObject &o);

	void setClient(const QString &id, const QString &secret);
	QString clientId() const;
	QString clientSecret() const;
	bool loggedIn() const;
	QString channelTitle() const;
	void logout();

	DeviceCode startLogin();
	Poll pollLogin(const QString &deviceCode, int *interval, QString *error);

	// The live video the HUD found; its live chat is what we act on.
	void setVideo(const QString &videoId);
	QString video() const;

	Result sendMessage(const QString &text);
	// The free chat reader's message ids differ from the API's: find the
	// message by author and text in the API's recent messages, then delete.
	Result deleteMessage(const QString &authorChannelId, const QString &text);
	Result ban(const QString &channelId, int seconds); // 0 = permanent
	Result unban(const QString &channelId);            // only bans made this session
	Result addModerator(const QString &channelId);
	int viewerCount(); // -1 when unknown

	std::function<void()> onTokensChanged = [] {};

private:
	struct Http {
		long status = 0;
		QByteArray body;
		QString error;
	};
	Http api(const char *method, const QString &pathAndQuery, const QJsonObject &body = {});
	bool refresh(QString *error);
	bool ensureToken(QString *error);
	QString liveChatId(QString *error);
	Result resultOf(const Http &r);
	void fetchChannelTitle();

	mutable std::mutex mu_;
	QString clientId_, clientSecret_, access_, refresh_, channelTitle_;
	qint64 expiresAtMs_ = 0;
	QString videoId_, liveChatId_;
	QMap<QString, QString> bans_; // channelId -> ban id
};
