#include "tiktok.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QSet>
#include <QTimeZone>
#include <QUrl>

#include <curl/curl.h>

namespace tt {

namespace {
// Per-thread: the chat poller requests every second and logs only failures.
thread_local bool quiet = false;

const char *AID = "8311";
const char *APP_NAME = "tiktok_live_studio";
const char *VERSION = "1.38.0";
const char *WWW = "https://www.tiktok.com";
const char *USER_AGENT = "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) "
			 "TikTokLIVEStudio/1.38.0 Chrome/140.0.0.0 Electron/38.0.0 Safari/537.36";

const std::map<QString, QString> HOST_BY_IDC = {
	{"useast5", "https://webcast16-normal-useast5.tiktokv.us"},
	{"useast8", "https://webcast16-normal-useast8.tiktokv.us"},
	{"alisg", "https://webcast16-normal-c-alisg.tiktokv.com"},
	{"useast1a", "https://webcast16-normal-c-useast1a.tiktokv.com"},
	{"no1a", "https://webcast16-normal-no1a.tiktokv.eu"},
};
const std::map<QString, QString> IDC_ALIAS = {
	{"ttp", "useast5"}, {"ttp2", "useast8"}, {"sg", "alisg"},    {"my", "alisg"},       {"va", "useast1a"},
	{"maliva", "useast1a"}, {"ie", "no1a"},  {"eu", "no1a"},      {"eu-ttp", "no1a"},    {"eu-ttp2", "no1a"},
	{"gcp", "no1a"},        {"useast2a", "no1a"},
};

QString enc(const QString &s)
{
	// encodeURIComponent: everything but A-Z a-z 0-9 - _ . ! ~ * ' ( )
	return QString::fromLatin1(QUrl::toPercentEncoding(s, "!~*'()"));
}

QString encodeParams(const Params &p)
{
	QStringList parts;
	for (const auto &[k, v] : p)
		parts << enc(k) + "=" + enc(v);
	return parts.join('&');
}

size_t onBody(char *ptr, size_t size, size_t n, void *ud)
{
	static_cast<std::string *>(ud)->append(ptr, size * n);
	return size * n;
}

size_t onHeader(char *ptr, size_t size, size_t n, void *ud)
{
	std::string line(ptr, size * n);
	const std::string key = "x-tt-logid:";
#ifdef _WIN32
	if (line.size() > key.size() && _strnicmp(line.c_str(), key.c_str(), key.size()) == 0) {
#else
	if (line.size() > key.size() && strncasecmp(line.c_str(), key.c_str(), key.size()) == 0) {
#endif
		std::string v = line.substr(key.size());
		while (!v.empty() && (v.front() == ' '))
			v.erase(v.begin());
		while (!v.empty() && (v.back() == '\r' || v.back() == '\n'))
			v.pop_back();
		*static_cast<std::string *>(ud) = v;
	}
	return size * n;
}

QString cookieValue(const std::vector<Cookie> &cookies, const char *name)
{
	for (const auto &c : cookies)
		if (c.name == QLatin1String(name) && !c.value.isEmpty())
			return c.value;
	return {};
}

QString cookieHeader(const std::vector<Cookie> &cookies)
{
	std::vector<std::pair<QString, QString>> list;
	auto set = [&](const QString &k, const QString &v) {
		for (auto &p : list)
			if (p.first == k) {
				p.second = v;
				return;
			}
		list.emplace_back(k, v);
	};
	for (const auto &c : cookies)
		if (!c.name.isEmpty())
			set(c.name, c.value);
	if (cookieValue(cookies, "sessionid").isEmpty() && !cookieValue(cookies, "sessionid_ss").isEmpty())
		set("sessionid", cookieValue(cookies, "sessionid_ss"));
	QStringList parts;
	for (const auto &[k, v] : list)
		parts << k + "=" + v;
	return parts.join("; ");
}

// TikTok hands back a full RTMP URL; OBS wants server and key split at the
// last path segment.
Push splitPushUrl(const QString &url)
{
	if (!url.startsWith("rtmp://") && !url.startsWith("rtmps://"))
		return {};
	int slash = url.lastIndexOf('/');
	if (slash <= url.indexOf("://") + 2)
		return {};
	Push p{url.left(slash + 1), url.mid(slash + 1)};
	if (p.key.isEmpty())
		return {};
	return p;
}

// Prefer the plain RTMP URL: other push_urls can use ByteDance transports OBS
// can't speak.
QString pickPushUrl(const QJsonObject &streamUrl)
{
	QStringList candidates{streamUrl.value("rtmp_push_url").toString()};
	for (const auto &v : streamUrl.value("push_urls").toArray())
		candidates << v.toString();
	for (const auto &c : candidates)
		if (c.startsWith("rtmp://") || c.startsWith("rtmps://"))
			return c;
	return {};
}

QString idStr(const QJsonObject &o, const char *strKey, const char *numKey)
{
	QString s = o.value(strKey).toString();
	if (!s.isEmpty())
		return s;
	const auto v = o.value(numKey);
	return v.isDouble() ? QString::number(static_cast<qint64>(v.toDouble())) : QString();
}

} // namespace

void setQuietThisThread(bool q)
{
	quiet = q;
}

bool Api::hasSession() const
{
	return !cookieValue(cookies, "sessionid").isEmpty() || !cookieValue(cookies, "sessionid_ss").isEmpty();
}

QString Api::idc() const
{
	QString v = cookieValue(cookies, "tt-target-idc");
	if (v.isEmpty())
		v = cookieValue(cookies, "store-idc");
	return v.toLower();
}

QString Api::region() const
{
	return cookieValue(cookies, "store-country-code");
}

std::vector<QString> Api::candidateHosts(const QString &override_) const
{
	std::vector<QString> list;
	auto add = [&](QString h) {
		while (h.endsWith('/'))
			h.chop(1);
		if (!h.isEmpty() && std::find(list.begin(), list.end(), h) == list.end())
			list.push_back(h);
	};
	add(override_);
	QString key = idc();
	if (auto it = IDC_ALIAS.find(key); it != IDC_ALIAS.end())
		key = it->second;
	if (auto it = HOST_BY_IDC.find(key); it != HOST_BY_IDC.end())
		add(it->second);
	if (region().compare("us", Qt::CaseInsensitive) == 0) {
		add(HOST_BY_IDC.at("useast5"));
		add(HOST_BY_IDC.at("useast8"));
	}
	for (const auto &[_, h] : HOST_BY_IDC)
		add(h);
	add("https://webcast.tiktokv.com");
	return list;
}

QJsonObject Api::request(const char *method, const QString &path, const Params &params, const Params *form,
			 const QString &base, bool common)
{
	const QByteArray body = requestRaw(method, path, params, form, base, common);
	const QJsonDocument doc = QJsonDocument::fromJson(body);
	if (!doc.isObject())
		throw ApiError(QString("Non-JSON response from %1").arg(path).toStdString());
	return doc.object();
}

QByteArray Api::requestRaw(const char *method, const QString &path, const Params &params, const Params *form,
			   const QString &base, bool common, const QJsonObject *json)
{
	Params query;
	if (common) {
		const QString lang = "en";
		query = {
			{"aid", AID},
			{"app_name", APP_NAME},
			{"channel", "studio"},
			{"device_platform", "mac"},
			{"version_code", VERSION},
			{"webcast_sdk_version", "1380"},
			{"live_mode", "6"},
			{"language", lang},
			{"app_language", lang},
			{"webcast_language", lang},
			{"device_id", "0"},
			{"install_id", "0"},
			{"timezone_name", QString::fromUtf8(QTimeZone::systemTimeZoneId())},
		};
		if (!region().isEmpty())
			query.emplace_back("priority_region", region());
		query.emplace_back("browser_language", lang);
		query.emplace_back("browser_platform", "MacIntel");
		query.emplace_back("browser_name", "Mozilla");
		query.emplace_back("browser_version", QString(USER_AGENT).mid(8));
	}
	for (const auto &p : params) {
		bool replaced = false;
		for (auto &q : query)
			if (q.first == p.first) {
				q.second = p.second;
				replaced = true;
			}
		if (!replaced)
			query.push_back(p);
	}

	const QString root = base.isEmpty() ? webcastBase : base;
	const QString url = root + path + (query.empty() ? QString() : "?" + encodeParams(query));
	const QString host = QUrl(root).host();

	CURL *curl = curl_easy_init();
	if (!curl)
		throw ApiError("curl init failed");
	struct curl_slist *headers = nullptr;
	auto addHeader = [&](const QString &h) { headers = curl_slist_append(headers, h.toUtf8().constData()); };
	addHeader("Accept: application/json, text/plain, */*");
	addHeader(json ? "Content-Type: application/json;charset=UTF-8"
		       : "Content-Type: application/x-www-form-urlencoded; charset=UTF-8");
	addHeader(QString("sdk_aid: ") + AID);
	addHeader(QString("Referer: ") + WWW + "/");
	const QString ck = cookieHeader(cookies);
	if (!ck.isEmpty())
		addHeader("Cookie: " + ck);
	if (!region().isEmpty())
		addHeader("x-tt-store-region: " + region());

	std::string body, logId;
	QByteArray postBody;
	const QByteArray urlBytes = url.toUtf8();
	curl_easy_setopt(curl, CURLOPT_URL, urlBytes.constData());
	curl_easy_setopt(curl, CURLOPT_USERAGENT, USER_AGENT);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, 20L);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, onBody);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
	curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, onHeader);
	curl_easy_setopt(curl, CURLOPT_HEADERDATA, &logId);
	if (strcmp(method, "POST") == 0) {
		postBody = json ? QJsonDocument(*json).toJson(QJsonDocument::Compact)
				: encodeParams(form ? *form : Params{}).toUtf8();
		const QString stub = QString::fromLatin1(QCryptographicHash::hash(postBody, QCryptographicHash::Md5).toHex());
		addHeader("x-ss-stub: " + stub);
		curl_easy_setopt(curl, CURLOPT_POST, 1L);
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, postBody.constData());
		curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(postBody.size()));
	}
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

	CURLcode rc = curl_easy_perform(curl);
	long http = 0;
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http);
	curl_slist_free_all(headers);
	curl_easy_cleanup(curl);

	if (rc != CURLE_OK) {
		log(QString("%1 %2%3 -> %4").arg(method, host, path, curl_easy_strerror(rc)));
		throw ApiError(QString("%1 %2").arg(path, curl_easy_strerror(rc)).toStdString());
	}
	const QByteArray raw = QByteArray::fromStdString(body);
	if (!quiet) {
		const QJsonDocument doc = QJsonDocument::fromJson(raw);
		QString line = QString("%1 %2%3 -> HTTP %4").arg(method, host, path).arg(http);
		if (doc.isObject() && doc.object().contains("status_code"))
			line += QString(" status_code=%1").arg(doc.object().value("status_code").toInt());
		if (!logId.empty())
			line += " logid=" + QString::fromStdString(logId);
		log(line);
	}
	if (http < 200 || http >= 300) {
		log(QString("HTTP %1 body: %2").arg(http).arg(QString::fromUtf8(raw.left(300)).simplified()));
		throw ApiError(QString("HTTP %1 from %2").arg(http).arg(path).toStdString());
	}
	return raw;
}

Account Api::accountInfo()
{
	const QJsonObject body = request("GET", "/passport/web/account/info/",
					 {{"aid", AID}, {"app_name", APP_NAME}, {"device_platform", "web_pc"}}, nullptr, WWW,
					 false);
	const QJsonObject d = body.value("data").toObject();
	Account a;
	a.userId = idStr(d, "user_id_str", "user_id");
	if (a.userId.isEmpty()) {
		ApiError e(apiMessage(body).toStdString());
		e.statusCode = body.value("status_code").toInt();
		throw e;
	}
	a.username = d.value("username").toString();
	a.nickname = d.value("screen_name").toString();
	if (a.nickname.isEmpty())
		a.nickname = d.value("name").toString();
	if (a.nickname.isEmpty())
		a.nickname = a.username;
	return a;
}

QJsonObject Api::createInfo(const QString &base)
{
	return request("GET", "/webcast/room/create_info/", {{"live_studio", "1"}}, nullptr, base);
}

QJsonObject Api::detectWebcastHost(const QString &override_)
{
	QJsonObject last;
	QString lastErr;
	for (const QString &base : candidateHosts(override_)) {
		try {
			QJsonObject body = createInfo(base);
			if (body.value("status_code").toInt() != CreateNotLoggedIn) {
				webcastBase = base;
				log("using webcast host " + QUrl(base).host());
				return body;
			}
			last = body;
		} catch (const std::exception &e) {
			lastErr = e.what();
		}
	}
	if (!last.isEmpty())
		return last;
	throw ApiError(lastErr.isEmpty() ? "No webcast host answered" : lastErr.toStdString());
}

QJsonObject Api::hashtags()
{
	return request("GET", "/webcast/room/hashtag/list/", {{"live_studio", "1"}});
}

QJsonObject Api::studioPermission()
{
	return request("GET", "/webcast/room/live_podcast/");
}

Room Api::createRoom(const QString &title, const QString &topicId, bool vertical)
{
	const Params form = {
		{"title", title.isEmpty() ? QStringLiteral("LIVE") : title},
		{"live_studio", "1"},
		{"gen_replay", "true"},
		{"chat_auth", "1"},
		{"gift_auth", "1"},
		{"chat_l2", "1"},
		{"star_comment_switch", "true"},
		{"cover_uri", ""},
		{"close_room_when_close_stream", "false"},
		{"hashtag_id", topicId.isEmpty() ? QStringLiteral("0") : topicId},
		{"game_tag_id", "0"},
		{"multi_stream_scene", "0"},
		{"multi_stream_source", vertical ? "1" : "0"},
	};
	const QJsonObject body = request("POST", "/webcast/room/create/", {}, &form);
	const int code = body.value("status_code").toInt();
	if (code != 0) {
		QString msg = QString("TikTok refused to create the LIVE: %1 (status_code %2).").arg(apiMessage(body)).arg(code);
		if (code == CreateNoLiveAuth)
			msg += " This account has no LIVE Studio access yet.";
		ApiError e(msg.toStdString());
		e.statusCode = code;
		throw e;
	}
	const QJsonObject d = body.value("data").toObject();
	Room r;
	r.roomId = idStr(d, "id_str", "id");
	r.pingRoomId = d.value("living_room_attrs").toObject().value("room_id_str").toString();
	if (r.pingRoomId.isEmpty())
		r.pingRoomId = r.roomId;
	r.streamId = idStr(d, "stream_id_str", "stream_id");
	r.title = d.value("title").toString();
	r.ownerHandle = d.value("owner").toObject().value("display_id").toString();
	r.push = splitPushUrl(pickPushUrl(d.value("stream_url").toObject()));
	return r;
}

int Api::ping(int status, const Room &room)
{
	const Params form = {{"status", QString::number(status)}, {"room_id", room.pingRoomId}, {"stream_id", room.streamId}};
	const QJsonObject body = request("POST", "/webcast/room/ping/anchor/", {}, &form);
	return body.value("status_code").toInt();
}

QJsonObject Api::postJson(const QString &path, const QJsonObject &body)
{
	const QByteArray raw = requestRaw("POST", path, {}, nullptr, {}, true, &body);
	const QJsonDocument doc = QJsonDocument::fromJson(raw);
	if (!doc.isObject())
		throw ApiError(QString("Non-JSON response from %1").arg(path).toStdString());
	return doc.object();
}

void Api::check(const QJsonObject &body)
{
	const int code = body.value("status_code").toInt();
	if (code == 0)
		return;
	ApiError e(QString("%1 (status_code %2)").arg(apiMessage(body)).arg(code).toStdString());
	e.statusCode = code;
	throw e;
}

QString Api::selfId()
{
	{
		std::lock_guard lk(selfMu_);
		if (!selfId_.isEmpty())
			return selfId_;
	}
	const QString id = accountInfo().userId;
	std::lock_guard lk(selfMu_);
	selfId_ = id;
	return id;
}

void Api::sendChat(const QString &roomId, const QString &text)
{
	check(postJson("/webcast/room/chat/", {{"room_id", roomId},
					       {"content", text},
					       {"emotes_with_index", ""},
					       {"client_start_timestamp_millisecond", QDateTime::currentMSecsSinceEpoch()}}));
}

void Api::mute(const QString &roomId, const QString &userId, int seconds)
{
	check(postJson("/webcast/room/silence/", {{"room_id", roomId},
						  {"user_id", userId},
						  {"duration", seconds},
						  {"silence_type", seconds != 0 ? 1 : 0}}));
}

void Api::unmute(const QString &roomId, const QString &userId)
{
	check(postJson("/webcast/room/unsilence/", {{"room_id", roomId}, {"user_id", userId}}));
}

void Api::block(const QString &roomId, const QString &userId)
{
	check(postJson("/webcast/room/kick/user/", {{"kick_uid", userId}, {"room_id", roomId}}));
}

void Api::unblock(const QString &roomId, const QString &userId)
{
	const Params form = {{"kick_uid", userId}, {"room_id", roomId}};
	check(request("POST", "/webcast/room/unkick/user/", {}, &form));
}

void Api::setModerator(const QString &roomId, const QString &userId, bool on)
{
	const Params form = {{"current_room_id", roomId},
			     {"update_type", on ? "3" : "2"}, // SetAdmin / UnSetAdmin
			     {"anchor_id", selfId()},
			     {"to_user_id", userId}};
	check(request("POST", "/webcast/user/admin/update/", {}, &form));
}

QString apiMessage(const QJsonObject &body)
{
	const QJsonObject d = body.value("data").toObject();
	for (const char *k : {"message", "prompts", "description", "error_msg"}) {
		const QString s = d.value(k).toString();
		if (!s.isEmpty())
			return s;
	}
	for (const char *k : {"message", "status_msg", "error_msg"}) {
		const QString s = body.value(k).toString();
		if (!s.isEmpty())
			return s;
	}
	return QString("status_code %1").arg(body.value("status_code").toInt());
}

// The topic list shape isn't documented: walk for {id, title}-looking objects.
std::vector<Topic> extractTopics(const QJsonObject &body)
{
	std::vector<Topic> out;
	QSet<QString> seen;
	std::function<void(const QJsonValue &, int)> walk = [&](const QJsonValue &node, int depth) {
		if (depth > 6 || out.size() >= 200)
			return;
		if (node.isArray()) {
			for (const auto &v : node.toArray())
				walk(v, depth + 1);
			return;
		}
		if (!node.isObject())
			return;
		const QJsonObject o = node.toObject();
		QString id = idStr(o, "id_str", "id");
		QString title = o.value("title").toString();
		if (title.isEmpty())
			title = o.value("show_name").toString();
		if (title.isEmpty())
			title = o.value("full_name").toString();
		if (!id.isEmpty() && id != "0" && !title.isEmpty() && !seen.contains(id)) {
			seen.insert(id);
			out.push_back({id, title});
		}
		for (auto it = o.begin(); it != o.end(); ++it)
			walk(it.value(), depth + 1);
	};
	walk(body.value("data"), 0);
	return out;
}

QString maskKey(const QString &key)
{
	if (key.size() <= 8)
		return QString(key.size(), '*');
	return key.left(4) + QString(std::min<qsizetype>(24, key.size() - 8), '*') + key.right(4);
}

} // namespace tt
