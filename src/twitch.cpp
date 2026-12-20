#include "twitch.hpp"
#include "http.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QUrl>
#include <QUrlQuery>

const char *TwitchApi::SCOPES = "chat:read chat:edit user:write:chat moderator:manage:banned_users "
				"moderator:manage:chat_messages moderator:read:chatters channel:manage:moderators";

namespace {
const QString ID = "https://id.twitch.tv/oauth2";
const QString HELIX = "https://api.twitch.tv/helix";

QJsonObject json(const QByteArray &b)
{
	return QJsonDocument::fromJson(b).object();
}

QString enc(const QString &s)
{
	return QString::fromLatin1(QUrl::toPercentEncoding(s));
}
} // namespace

QJsonObject TwitchApi::save() const
{
	std::lock_guard lk(mu_);
	return {{"clientId", clientId_}, {"access", access_}, {"refresh", refresh_},
		{"userId", userId_},     {"login", login_},   {"channel", channel_}};
}

void TwitchApi::load(const QJsonObject &o)
{
	std::lock_guard lk(mu_);
	clientId_ = o.value("clientId").toString();
	access_ = o.value("access").toString();
	refresh_ = o.value("refresh").toString();
	userId_ = o.value("userId").toString();
	login_ = o.value("login").toString();
	channel_ = o.value("channel").toString();
}

void TwitchApi::setClientId(const QString &id)
{
	std::lock_guard lk(mu_);
	if (id != clientId_) {
		clientId_ = id;
		access_.clear();
		refresh_.clear();
	}
}

QString TwitchApi::clientId() const
{
	std::lock_guard lk(mu_);
	return clientId_;
}

bool TwitchApi::loggedIn() const
{
	std::lock_guard lk(mu_);
	return !access_.isEmpty();
}

QString TwitchApi::login() const
{
	std::lock_guard lk(mu_);
	return login_;
}

void TwitchApi::logout()
{
	QString cid, token;
	{
		std::lock_guard lk(mu_);
		cid = clientId_;
		token = access_;
		access_.clear();
		refresh_.clear();
		userId_.clear();
		login_.clear();
		channelId_.clear();
	}
	if (!token.isEmpty())
		http::request("POST", ID + "/revoke", {"Content-Type: application/x-www-form-urlencoded"},
			      http::formEncode({{"client_id", cid}, {"token", token}}).toUtf8());
	onTokensChanged();
}

TwitchApi::DeviceCode TwitchApi::startLogin()
{
	DeviceCode d;
	const QString cid = clientId();
	if (cid.isEmpty()) {
		d.error = "Set your Twitch app's Client ID first";
		return d;
	}
	const auto r = http::request("POST", ID + "/device", {"Content-Type: application/x-www-form-urlencoded"},
				     http::formEncode({{"client_id", cid}, {"scopes", SCOPES}}).toUtf8());
	const QJsonObject o = json(r.body);
	if (!r.ok()) {
		d.error = r.error.isEmpty() ? o.value("message").toString(QString("HTTP %1").arg(r.status)) : r.error;
		return d;
	}
	d.deviceCode = o.value("device_code").toString();
	d.userCode = o.value("user_code").toString();
	d.verificationUri = o.value("verification_uri").toString();
	d.interval = std::max(1, o.value("interval").toInt(5));
	d.expiresIn = o.value("expires_in").toInt(1800);
	return d;
}

TwitchApi::Poll TwitchApi::pollLogin(const QString &deviceCode, QString *error)
{
	const auto r = http::request("POST", ID + "/token", {"Content-Type: application/x-www-form-urlencoded"},
				     http::formEncode({{"client_id", clientId()},
						       {"scopes", SCOPES},
						       {"device_code", deviceCode},
						       {"grant_type", "urn:ietf:params:oauth:grant-type:device_code"}})
					     .toUtf8());
	const QJsonObject o = json(r.body);
	if (!r.ok()) {
		const QString msg = o.value("message").toString();
		if (msg == "authorization_pending")
			return Poll::Pending;
		if (msg.contains("expired"))
			return Poll::Expired;
		if (msg.contains("denied"))
			return Poll::Denied;
		if (error)
			*error = msg.isEmpty() ? (r.error.isEmpty() ? QString("HTTP %1").arg(r.status) : r.error) : msg;
		return Poll::Error;
	}
	{
		std::lock_guard lk(mu_);
		access_ = o.value("access_token").toString();
		refresh_ = o.value("refresh_token").toString();
		channelId_.clear();
	}
	validate(error);
	onTokensChanged();
	return Poll::Done;
}

bool TwitchApi::refresh(QString *error)
{
	QString cid, rt;
	{
		std::lock_guard lk(mu_);
		cid = clientId_;
		rt = refresh_;
	}
	if (rt.isEmpty())
		return false;
	// Public (no secret) clients refresh with the client ID alone.
	const auto r = http::request("POST", ID + "/token", {"Content-Type: application/x-www-form-urlencoded"},
				     http::formEncode({{"client_id", cid}, {"grant_type", "refresh_token"}, {"refresh_token", rt}})
					     .toUtf8());
	const QJsonObject o = json(r.body);
	if (!r.ok()) {
		if (error)
			*error = o.value("message").toString("Twitch refused to refresh the login");
		if (r.status == 400 || r.status == 401) {
			std::lock_guard lk(mu_);
			access_.clear();
			refresh_.clear();
		}
		onTokensChanged();
		return false;
	}
	{
		std::lock_guard lk(mu_);
		access_ = o.value("access_token").toString();
		refresh_ = o.value("refresh_token").toString(refresh_);
	}
	onTokensChanged();
	return true;
}

bool TwitchApi::validate(QString *error)
{
	for (int attempt = 0; attempt < 2; ++attempt) {
		QString token;
		{
			std::lock_guard lk(mu_);
			token = access_;
		}
		if (token.isEmpty())
			return false;
		const auto r = http::request("GET", ID + "/validate", {"Authorization: OAuth " + token});
		if (r.ok()) {
			const QJsonObject o = json(r.body);
			std::lock_guard lk(mu_);
			userId_ = o.value("user_id").toString();
			login_ = o.value("login").toString();
			return true;
		}
		if (r.status != 401) {
			if (error)
				*error = r.error.isEmpty() ? QString("validate: HTTP %1").arg(r.status) : r.error;
			return true; // network trouble: keep the login
		}
		if (attempt == 0 && !refresh(error))
			return false;
	}
	return false;
}

void TwitchApi::setChannel(const QString &login)
{
	std::lock_guard lk(mu_);
	const QString l = login.trimmed().toLower().remove('#');
	if (l != channel_) {
		channel_ = l;
		channelId_.clear();
	}
}

TwitchApi::Http TwitchApi::helix(const char *method, const QString &pathAndQuery, const QJsonObject &body)
{
	Http out;
	for (int attempt = 0; attempt < 2; ++attempt) {
		QString cid, token;
		{
			std::lock_guard lk(mu_);
			cid = clientId_;
			token = access_;
		}
		if (token.isEmpty()) {
			out.error = "Not logged in to Twitch";
			return out;
		}
		QStringList headers{"Client-Id: " + cid, "Authorization: Bearer " + token};
		QByteArray payload;
		if (!body.isEmpty()) {
			headers << "Content-Type: application/json";
			payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
		}
		const auto r = http::request(method, HELIX + pathAndQuery, headers, payload);
		out.status = r.status;
		out.body = r.body;
		out.error = r.error;
		if (r.status == 401 && attempt == 0 && refresh(&out.error))
			continue;
		break;
	}
	return out;
}

TwitchApi::Result TwitchApi::resultOf(const Http &r)
{
	Result res;
	res.ok = r.status >= 200 && r.status < 300;
	if (!res.ok) {
		const QJsonObject o = json(r.body);
		res.error = o.value("message").toString();
		if (res.error.isEmpty())
			res.error = r.error.isEmpty() ? QString("HTTP %1").arg(r.status) : r.error;
	}
	return res;
}

QString TwitchApi::userIdForLogin(const QString &login)
{
	const auto r = helix("GET", "/users?login=" + enc(login));
	const QJsonArray data = json(r.body).value("data").toArray();
	return data.isEmpty() ? QString() : data.first().toObject().value("id").toString();
}

QString TwitchApi::broadcasterId()
{
	QString channel, cached, self;
	{
		std::lock_guard lk(mu_);
		channel = channel_;
		cached = channelId_;
		self = userId_;
	}
	if (!cached.isEmpty())
		return cached;
	const QString id = channel.isEmpty() ? self : userIdForLogin(channel);
	std::lock_guard lk(mu_);
	channelId_ = id;
	return id;
}

TwitchApi::Result TwitchApi::sendMessage(const QString &text, const QString &replyToId)
{
	const QString bid = broadcasterId();
	QString sender;
	{
		std::lock_guard lk(mu_);
		sender = userId_;
	}
	QJsonObject body{{"broadcaster_id", bid}, {"sender_id", sender}, {"message", text}};
	if (!replyToId.isEmpty())
		body["reply_parent_message_id"] = replyToId;
	const auto r = helix("POST", "/chat/messages", body);
	Result res = resultOf(r);
	if (res.ok) {
		const QJsonArray data = json(r.body).value("data").toArray();
		const QJsonObject d = data.isEmpty() ? QJsonObject() : data.first().toObject();
		if (!d.value("is_sent").toBool(true)) {
			res.ok = false;
			res.error = d.value("drop_reason").toObject().value("message").toString("Twitch dropped the message");
		}
	}
	return res;
}

TwitchApi::Result TwitchApi::deleteMessage(const QString &messageId)
{
	QString mod;
	{
		std::lock_guard lk(mu_);
		mod = userId_;
	}
	return resultOf(helix("DELETE", "/moderation/chat?broadcaster_id=" + broadcasterId() + "&moderator_id=" + mod +
						"&message_id=" + enc(messageId)));
}

TwitchApi::Result TwitchApi::ban(const QString &userId, int seconds, const QString &reason)
{
	QString mod;
	{
		std::lock_guard lk(mu_);
		mod = userId_;
	}
	QJsonObject data{{"user_id", userId}};
	if (seconds > 0)
		data["duration"] = seconds;
	if (!reason.isEmpty())
		data["reason"] = reason;
	return resultOf(helix("POST", "/moderation/bans?broadcaster_id=" + broadcasterId() + "&moderator_id=" + mod,
			      QJsonObject{{"data", data}}));
}

TwitchApi::Result TwitchApi::unban(const QString &userId)
{
	QString mod;
	{
		std::lock_guard lk(mu_);
		mod = userId_;
	}
	return resultOf(helix("DELETE", "/moderation/bans?broadcaster_id=" + broadcasterId() + "&moderator_id=" + mod +
						"&user_id=" + enc(userId)));
}

TwitchApi::Result TwitchApi::addModerator(const QString &userId)
{
	return resultOf(helix("POST", "/moderation/moderators?broadcaster_id=" + broadcasterId() + "&user_id=" + enc(userId)));
}

QList<TwitchApi::Chatter> TwitchApi::chatters(int *total, QString *error)
{
	QList<Chatter> out;
	QString mod;
	{
		std::lock_guard lk(mu_);
		mod = userId_;
	}
	QString cursor;
	for (int page = 0; page < 5; ++page) {
		QString q = "/chat/chatters?first=1000&broadcaster_id=" + broadcasterId() + "&moderator_id=" + mod;
		if (!cursor.isEmpty())
			q += "&after=" + enc(cursor);
		const auto r = helix("GET", q);
		if (r.status < 200 || r.status >= 300) {
			if (error)
				*error = resultOf(r).error;
			break;
		}
		const QJsonObject o = json(r.body);
		if (total)
			*total = o.value("total").toInt();
		for (const auto &v : o.value("data").toArray()) {
			const QJsonObject c = v.toObject();
			out.append({c.value("user_id").toString(), c.value("user_login").toString(), c.value("user_name").toString()});
		}
		cursor = o.value("pagination").toObject().value("cursor").toString();
		if (cursor.isEmpty())
			break;
	}
	return out;
}

int TwitchApi::viewerCount(bool *live)
{
	const auto r = helix("GET", "/streams?user_id=" + broadcasterId());
	if (r.status < 200 || r.status >= 300)
		return -1;
	const QJsonArray data = json(r.body).value("data").toArray();
	if (live)
		*live = !data.isEmpty();
	return data.isEmpty() ? 0 : data.first().toObject().value("viewer_count").toInt();
}
