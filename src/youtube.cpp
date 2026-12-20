#include "youtube.hpp"
#include "http.hpp"

#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QUrl>

namespace {
const QString OAUTH = "https://oauth2.googleapis.com";
const QString YT = "https://www.googleapis.com/youtube/v3";
const char *SCOPE = "https://www.googleapis.com/auth/youtube";

QJsonObject json(const QByteArray &b)
{
	return QJsonDocument::fromJson(b).object();
}

QString enc(const QString &s)
{
	return QString::fromLatin1(QUrl::toPercentEncoding(s));
}

QString googleError(const QJsonObject &o)
{
	const QJsonValue e = o.value("error");
	if (e.isObject())
		return e.toObject().value("message").toString();
	const QString d = o.value("error_description").toString();
	return d.isEmpty() ? e.toString() : d;
}

qint64 nowMs()
{
	return QDateTime::currentMSecsSinceEpoch();
}
} // namespace

QJsonObject YouTubeApi::save() const
{
	std::lock_guard lk(mu_);
	return {{"clientId", clientId_},   {"clientSecret", clientSecret_}, {"access", access_},
		{"refresh", refresh_},     {"expiresAtMs", double(expiresAtMs_)}, {"channelTitle", channelTitle_}};
}

void YouTubeApi::load(const QJsonObject &o)
{
	std::lock_guard lk(mu_);
	clientId_ = o.value("clientId").toString();
	clientSecret_ = o.value("clientSecret").toString();
	access_ = o.value("access").toString();
	refresh_ = o.value("refresh").toString();
	expiresAtMs_ = qint64(o.value("expiresAtMs").toDouble());
	channelTitle_ = o.value("channelTitle").toString();
}

void YouTubeApi::setClient(const QString &id, const QString &secret)
{
	std::lock_guard lk(mu_);
	if (id != clientId_ || secret != clientSecret_) {
		clientId_ = id;
		clientSecret_ = secret;
		access_.clear();
		refresh_.clear();
		expiresAtMs_ = 0;
	}
}

QString YouTubeApi::clientId() const
{
	std::lock_guard lk(mu_);
	return clientId_;
}

QString YouTubeApi::clientSecret() const
{
	std::lock_guard lk(mu_);
	return clientSecret_;
}

bool YouTubeApi::loggedIn() const
{
	std::lock_guard lk(mu_);
	return !refresh_.isEmpty() || !access_.isEmpty();
}

QString YouTubeApi::channelTitle() const
{
	std::lock_guard lk(mu_);
	return channelTitle_;
}

void YouTubeApi::logout()
{
	QString token;
	{
		std::lock_guard lk(mu_);
		token = refresh_.isEmpty() ? access_ : refresh_;
		access_.clear();
		refresh_.clear();
		channelTitle_.clear();
		expiresAtMs_ = 0;
		liveChatId_.clear();
		bans_.clear();
	}
	if (!token.isEmpty())
		http::request("POST", OAUTH + "/revoke?token=" + enc(token), {"Content-Type: application/x-www-form-urlencoded"});
	onTokensChanged();
}

YouTubeApi::DeviceCode YouTubeApi::startLogin()
{
	DeviceCode d;
	const QString cid = clientId();
	if (cid.isEmpty() || clientSecret().isEmpty()) {
		d.error = "Set your Google OAuth client ID and secret first";
		return d;
	}
	const auto r = http::request("POST", OAUTH + "/device/code", {"Content-Type: application/x-www-form-urlencoded"},
				     http::formEncode({{"client_id", cid}, {"scope", SCOPE}}).toUtf8());
	const QJsonObject o = json(r.body);
	if (!r.ok()) {
		d.error = r.error.isEmpty() ? googleError(o) : r.error;
		if (d.error.isEmpty())
			d.error = QString("HTTP %1").arg(r.status);
		return d;
	}
	d.deviceCode = o.value("device_code").toString();
	d.userCode = o.value("user_code").toString();
	d.verificationUrl = o.value("verification_url").toString("https://www.google.com/device");
	d.interval = std::max(1, o.value("interval").toInt(5));
	d.expiresIn = o.value("expires_in").toInt(1800);
	return d;
}

YouTubeApi::Poll YouTubeApi::pollLogin(const QString &deviceCode, int *interval, QString *error)
{
	const auto r = http::request("POST", OAUTH + "/token", {"Content-Type: application/x-www-form-urlencoded"},
				     http::formEncode({{"client_id", clientId()},
						       {"client_secret", clientSecret()},
						       {"device_code", deviceCode},
						       {"grant_type", "urn:ietf:params:oauth:grant-type:device_code"}})
					     .toUtf8());
	const QJsonObject o = json(r.body);
	if (!r.ok()) {
		const QString e = o.value("error").toString();
		if (e == "authorization_pending")
			return Poll::Pending;
		if (e == "slow_down") {
			if (interval)
				*interval += 5;
			return Poll::Pending;
		}
		if (e == "expired_token")
			return Poll::Expired;
		if (e == "access_denied")
			return Poll::Denied;
		if (error)
			*error = googleError(o).isEmpty() ? (r.error.isEmpty() ? QString("HTTP %1").arg(r.status) : r.error)
							  : googleError(o);
		return Poll::Error;
	}
	{
		std::lock_guard lk(mu_);
		access_ = o.value("access_token").toString();
		refresh_ = o.value("refresh_token").toString(refresh_);
		expiresAtMs_ = nowMs() + qint64(o.value("expires_in").toInt(3600)) * 1000;
	}
	fetchChannelTitle();
	onTokensChanged();
	return Poll::Done;
}

bool YouTubeApi::refresh(QString *error)
{
	QString cid, secret, rt;
	{
		std::lock_guard lk(mu_);
		cid = clientId_;
		secret = clientSecret_;
		rt = refresh_;
	}
	if (rt.isEmpty()) {
		if (error)
			*error = "Not logged in to YouTube";
		return false;
	}
	const auto r = http::request("POST", OAUTH + "/token", {"Content-Type: application/x-www-form-urlencoded"},
				     http::formEncode({{"client_id", cid},
						       {"client_secret", secret},
						       {"refresh_token", rt},
						       {"grant_type", "refresh_token"}})
					     .toUtf8());
	const QJsonObject o = json(r.body);
	if (!r.ok()) {
		if (error)
			*error = googleError(o).isEmpty() ? QString("Google refused to refresh the login") : googleError(o);
		if (o.value("error").toString() == "invalid_grant") {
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
		expiresAtMs_ = nowMs() + qint64(o.value("expires_in").toInt(3600)) * 1000;
	}
	onTokensChanged();
	return true;
}

bool YouTubeApi::ensureToken(QString *error)
{
	bool fresh;
	{
		std::lock_guard lk(mu_);
		fresh = !access_.isEmpty() && nowMs() < expiresAtMs_ - 60000;
	}
	return fresh || refresh(error);
}

void YouTubeApi::fetchChannelTitle()
{
	const auto r = api("GET", "/channels?part=snippet&mine=true");
	const QJsonArray items = json(r.body).value("items").toArray();
	if (items.isEmpty())
		return;
	std::lock_guard lk(mu_);
	channelTitle_ = items.first().toObject().value("snippet").toObject().value("title").toString();
}

YouTubeApi::Http YouTubeApi::api(const char *method, const QString &pathAndQuery, const QJsonObject &body)
{
	Http out;
	for (int attempt = 0; attempt < 2; ++attempt) {
		if (!ensureToken(&out.error))
			return out;
		QString token;
		{
			std::lock_guard lk(mu_);
			token = access_;
		}
		QStringList headers{"Authorization: Bearer " + token};
		QByteArray payload;
		if (!body.isEmpty()) {
			headers << "Content-Type: application/json";
			payload = QJsonDocument(body).toJson(QJsonDocument::Compact);
		}
		const auto r = http::request(method, YT + pathAndQuery, headers, payload);
		out.status = r.status;
		out.body = r.body;
		out.error = r.error;
		if (r.status == 401 && attempt == 0) {
			std::lock_guard lk(mu_);
			expiresAtMs_ = 0; // force a refresh
			continue;
		}
		break;
	}
	return out;
}

YouTubeApi::Result YouTubeApi::resultOf(const Http &r)
{
	Result res;
	res.ok = r.status >= 200 && r.status < 300;
	if (!res.ok) {
		res.error = googleError(json(r.body));
		if (res.error.isEmpty())
			res.error = r.error.isEmpty() ? QString("HTTP %1").arg(r.status) : r.error;
	}
	return res;
}

void YouTubeApi::setVideo(const QString &videoId)
{
	std::lock_guard lk(mu_);
	if (videoId != videoId_) {
		videoId_ = videoId;
		liveChatId_.clear();
	}
}

QString YouTubeApi::video() const
{
	std::lock_guard lk(mu_);
	return videoId_;
}

QString YouTubeApi::liveChatId(QString *error)
{
	QString vid, cached;
	{
		std::lock_guard lk(mu_);
		vid = videoId_;
		cached = liveChatId_;
	}
	if (!cached.isEmpty())
		return cached;
	if (vid.isEmpty()) {
		if (error)
			*error = "No YouTube live stream found yet";
		return {};
	}
	const auto r = api("GET", "/videos?part=liveStreamingDetails&id=" + enc(vid));
	const QJsonArray items = json(r.body).value("items").toArray();
	const QString id = items.isEmpty() ? QString()
					   : items.first().toObject().value("liveStreamingDetails").toObject().value("activeLiveChatId").toString();
	if (id.isEmpty() && error)
		*error = r.status >= 200 && r.status < 300 ? QString("That stream has no active live chat") : resultOf(r).error;
	std::lock_guard lk(mu_);
	liveChatId_ = id;
	return id;
}

YouTubeApi::Result YouTubeApi::sendMessage(const QString &text)
{
	Result res;
	const QString chat = liveChatId(&res.error);
	if (chat.isEmpty())
		return res;
	return resultOf(api("POST", "/liveChat/messages?part=snippet",
			    QJsonObject{{"snippet", QJsonObject{{"liveChatId", chat},
							       {"type", "textMessageEvent"},
							       {"textMessageDetails", QJsonObject{{"messageText", text}}}}}}));
}

YouTubeApi::Result YouTubeApi::deleteMessage(const QString &authorChannelId, const QString &text)
{
	Result res;
	const QString chat = liveChatId(&res.error);
	if (chat.isEmpty())
		return res;
	const auto r = api("GET", "/liveChat/messages?part=snippet&maxResults=2000&liveChatId=" + enc(chat));
	if (r.status < 200 || r.status >= 300)
		return resultOf(r);
	QString id;
	const QJsonArray items = json(r.body).value("items").toArray();
	for (int i = items.size() - 1; i >= 0 && id.isEmpty(); --i) { // newest last
		const QJsonObject it = items[i].toObject();
		const QJsonObject s = it.value("snippet").toObject();
		if (s.value("authorChannelId").toString() == authorChannelId &&
		    (text.isEmpty() || s.value("displayMessage").toString().trimmed() == text.trimmed()))
			id = it.value("id").toString();
	}
	if (id.isEmpty()) {
		res.error = "Couldn't find that message in YouTube's recent chat";
		return res;
	}
	return resultOf(api("DELETE", "/liveChat/messages?id=" + enc(id)));
}

YouTubeApi::Result YouTubeApi::ban(const QString &channelId, int seconds)
{
	Result res;
	const QString chat = liveChatId(&res.error);
	if (chat.isEmpty())
		return res;
	QJsonObject snippet{{"liveChatId", chat},
			    {"type", seconds > 0 ? "temporary" : "permanent"},
			    {"bannedUserDetails", QJsonObject{{"channelId", channelId}}}};
	if (seconds > 0)
		snippet["banDurationSeconds"] = QString::number(seconds);
	const auto r = api("POST", "/liveChat/bans?part=snippet", QJsonObject{{"snippet", snippet}});
	res = resultOf(r);
	if (res.ok) {
		std::lock_guard lk(mu_);
		bans_[channelId] = json(r.body).value("id").toString();
	}
	return res;
}

YouTubeApi::Result YouTubeApi::unban(const QString &channelId)
{
	QString banId;
	{
		std::lock_guard lk(mu_);
		banId = bans_.value(channelId);
	}
	if (banId.isEmpty())
		return {false, "Only bans made from this dock since OBS started can be undone here; use YouTube Studio for others"};
	const Result res = resultOf(api("DELETE", "/liveChat/bans?id=" + enc(banId)));
	if (res.ok) {
		std::lock_guard lk(mu_);
		bans_.remove(channelId);
	}
	return res;
}

YouTubeApi::Result YouTubeApi::addModerator(const QString &channelId)
{
	Result res;
	const QString chat = liveChatId(&res.error);
	if (chat.isEmpty())
		return res;
	return resultOf(api("POST", "/liveChat/moderators?part=snippet",
			    QJsonObject{{"snippet", QJsonObject{{"liveChatId", chat},
							       {"moderatorDetails", QJsonObject{{"channelId", channelId}}}}}}));
}

int YouTubeApi::viewerCount()
{
	const QString vid = video();
	if (vid.isEmpty())
		return -1;
	const auto r = api("GET", "/videos?part=liveStreamingDetails&id=" + enc(vid));
	const QJsonArray items = json(r.body).value("items").toArray();
	if (items.isEmpty())
		return -1;
	const QJsonObject d = items.first().toObject().value("liveStreamingDetails").toObject();
	{
		std::lock_guard lk(mu_);
		if (liveChatId_.isEmpty())
			liveChatId_ = d.value("activeLiveChatId").toString();
	}
	const QJsonValue v = d.value("concurrentViewers");
	return v.isString() ? v.toString().toInt() : (v.isDouble() ? v.toInt() : -1);
}
