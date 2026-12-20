#pragma once
// Twitch account for chatting and moderating from OBS: device-code login (the
// user approves on twitch.tv; no password or client secret here), then Helix
// calls for sending messages, deleting them, timeouts/bans, moderators,
// the chatter list and the viewer count. Blocking: call from worker threads.

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <mutex>

class TwitchApi {
public:
	struct DeviceCode {
		QString deviceCode, userCode, verificationUri, error;
		int interval = 5, expiresIn = 0;
	};
	enum class Poll { Pending, Done, Expired, Denied, Error };
	struct Chatter {
		QString id, login, name;
	};
	struct Result {
		bool ok = false;
		QString error;
	};

	// Persisted state (twitch-auth.json).
	QJsonObject save() const;
	void load(const QJsonObject &o);

	void setClientId(const QString &id);
	QString clientId() const;
	bool loggedIn() const;
	QString login() const;
	void logout();

	DeviceCode startLogin();
	Poll pollLogin(const QString &deviceCode, QString *error);
	// Checks the token with Twitch (required at startup and hourly); refreshes
	// it when expired. Returns false if the user has to log in again.
	bool validate(QString *error = nullptr);

	// The channel being moderated: by default the logged-in account.
	void setChannel(const QString &login);
	QString broadcasterId();

	Result sendMessage(const QString &text, const QString &replyToId = {});
	Result deleteMessage(const QString &messageId);
	Result ban(const QString &userId, int seconds, const QString &reason); // seconds 0 = permanent
	Result unban(const QString &userId);
	Result addModerator(const QString &userId);
	QList<Chatter> chatters(int *total = nullptr, QString *error = nullptr);
	int viewerCount(bool *live = nullptr); // -1 on error
	QString userIdForLogin(const QString &login);

	std::function<void()> onTokensChanged = [] {};

	static const char *SCOPES;

private:
	struct Http {
		long status = 0;
		QByteArray body;
		QString error;
	};
	Http helix(const char *method, const QString &pathAndQuery, const QJsonObject &body = {});
	bool refresh(QString *error);
	Result resultOf(const Http &r);

	mutable std::mutex mu_;
	QString clientId_, access_, refresh_, userId_, login_;
	QString channel_, channelId_;
};
