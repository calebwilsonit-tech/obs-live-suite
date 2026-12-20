#include "hud.hpp"

#include <obs-module.h>
#include <util/platform.h>

#include <QCoreApplication>
#include <QFile>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSslSocket>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

#include <chrono>

namespace {

const char *BROWSER_UA = "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36";

void hlog(const QString &m)
{
	blog(LOG_INFO, "[obs-live-suite] hud: %s", m.toUtf8().constData());
}

// ---- minimal protobuf reader (wire format only) -------------------------

struct Pb {
	const uint8_t *p, *end;
	explicit Pb(const QByteArray &b) : p(reinterpret_cast<const uint8_t *>(b.constData())), end(p + b.size()) {}
	bool ok = true;

	uint64_t varint()
	{
		uint64_t v = 0;
		for (int shift = 0; p < end && shift < 64; shift += 7) {
			const uint8_t b = *p++;
			v |= uint64_t(b & 0x7f) << shift;
			if (!(b & 0x80))
				return v;
		}
		ok = false;
		return v;
	}
	bool next(int &field, int &wire)
	{
		if (!ok || p >= end)
			return false;
		const uint64_t key = varint();
		field = int(key >> 3);
		wire = int(key & 7);
		return ok;
	}
	QByteArray bytes()
	{
		const uint64_t n = varint();
		if (!ok || n > uint64_t(end - p)) {
			ok = false;
			return {};
		}
		QByteArray out(reinterpret_cast<const char *>(p), int(n));
		p += n;
		return out;
	}
	void skip(int wire)
	{
		switch (wire) {
		case 0:
			varint();
			break;
		case 1:
			p = (end - p >= 8) ? p + 8 : (ok = false, end);
			break;
		case 2:
			bytes();
			break;
		case 5:
			p = (end - p >= 4) ? p + 4 : (ok = false, end);
			break;
		default:
			ok = false;
		}
	}
};

// Collects the scalar/bytes fields of one message, keyed by field number
// (last value wins; good enough for the fields used here).
struct Fields {
	QMap<int, uint64_t> num;
	QMap<int, QByteArray> buf;
	explicit Fields(const QByteArray &b)
	{
		Pb r(b);
		int f, w;
		while (r.next(f, w)) {
			if (w == 0)
				num[f] = r.varint();
			else if (w == 2)
				buf[f] = r.bytes();
			else
				r.skip(w);
		}
	}
	QString str(int f) const { return QString::fromUtf8(buf.value(f)); }
	qint64 n(int f) const { return qint64(num.value(f)); }
};

QString tiktokUser(const QByteArray &userMsg)
{
	const Fields u(userMsg);
	QString name = u.str(3); // nickname
	if (name.isEmpty())
		name = u.str(38); // display_id (@handle)
	return name.isEmpty() ? QStringLiteral("TikToker") : name;
}

QString youtubeText(const QJsonObject &msg)
{
	QString out;
	for (const auto &v : msg.value("runs").toArray()) {
		const QJsonObject run = v.toObject();
		if (run.contains("text"))
			out += run.value("text").toString();
		else if (run.contains("emoji")) {
			const QJsonArray sc = run.value("emoji").toObject().value("shortcuts").toArray();
			out += sc.isEmpty() ? QString() : sc.first().toString();
		}
	}
	if (out.isEmpty())
		out = msg.value("simpleText").toString();
	return out;
}

QString ytAuthor(const QJsonObject &r)
{
	const QString a = r.value("authorName").toObject().value("simpleText").toString();
	return a.isEmpty() ? QStringLiteral("YouTube Viewer") : a;
}

// Twitch IRCv3 tag values escape ; space \ CR LF.
QString unescapeTag(QString v)
{
	QString out;
	for (int i = 0; i < v.size(); ++i) {
		if (v[i] == '\\' && i + 1 < v.size()) {
			const QChar c = v[++i];
			out += c == 's' ? QChar(' ') : c == ':' ? QChar(';') : c == 'r' ? QChar('\r') : c == 'n' ? QChar('\n') : c;
		} else {
			out += v[i];
		}
	}
	return out;
}

} // namespace

Hud::Hud(tt::Api &api) : api_(api) {}

Hud::~Hud()
{
	stop();
}

void Hud::start(int port, const Accounts &accounts)
{
	acc_ = accounts;
	ctx_ = new QObject;
	ctx_->moveToThread(QCoreApplication::instance()->thread());

	status_ = QJsonObject{
		{"twitch", QJsonObject{{"handle", acc_.twitch}, {"state", "CONNECTING"}, {"live", false}}},
		{"youtube", QJsonObject{{"handle", acc_.youtube}, {"state", "WAITING FOR LIVE"}, {"live", false}}},
		{"tiktok", QJsonObject{{"handle", acc_.tiktok}, {"state", "WAITING FOR LIVE"}, {"live", false}}},
	};

	server_ = new QTcpServer(ctx_);
	if (!server_->listen(QHostAddress::LocalHost, quint16(port))) {
		hlog(QString("could not listen on 127.0.0.1:%1: %2").arg(port).arg(server_->errorString()));
	} else {
		port_ = port;
		hlog(QString("overlays on http://127.0.0.1:%1/").arg(port));
	}
	QObject::connect(server_, &QTcpServer::newConnection, ctx_, [this] { onConnection(); });

	keepalive_ = new QTimer(ctx_);
	keepalive_->setInterval(15000);
	QObject::connect(keepalive_, &QTimer::timeout, ctx_, [this] {
		for (QTcpSocket *s : sse_)
			s->write(": ping\n\n");
	});
	keepalive_->start();

	twitchRetry_ = new QTimer(ctx_);
	twitchRetry_->setSingleShot(true);
	QObject::connect(twitchRetry_, &QTimer::timeout, ctx_, [this] { twitchConnect(); });
	twitchConnect();

	net_ = new QNetworkAccessManager(ctx_);
	ytTimer_ = new QTimer(ctx_);
	ytTimer_->setSingleShot(true);
	youtubeCheck();
}

void Hud::stop()
{
	setTikTokRoom({}, {});
	if (ttThread_.joinable())
		ttThread_.join();
	if (ctx_) {
		delete ctx_;
		ctx_ = nullptr;
		server_ = nullptr;
		twitch_ = nullptr;
		net_ = nullptr;
		sse_.clear();
	}
}

void Hud::setStatus(const QString &platform, const QString &state, bool live)
{
	std::lock_guard lk(mu_);
	QJsonObject o = status_.value(platform).toObject();
	o["state"] = state;
	o["live"] = live;
	status_[platform] = o;
}

QJsonObject Hud::snapshot()
{
	std::lock_guard lk(mu_);
	QJsonArray chat;
	for (const auto &c : recentChat_)
		chat.append(c);
	return QJsonObject{
		{"accounts", QJsonObject{{"twitch", acc_.twitch}, {"youtube", acc_.youtube}, {"tiktok", acc_.tiktok}}},
		{"status", status_},
		{"recent_chat", chat},
	};
}

void Hud::setGoal(const Goal &goal)
{
	QJsonObject ev;
	{
		std::lock_guard lk(mu_);
		goal_ = goal;
		ev = hudEvent();
	}
	broadcast(ev);
}

Hud::Goal Hud::goal()
{
	std::lock_guard lk(mu_);
	return goal_;
}

QJsonObject Hud::hudEvent()
{
	const QString label = goal_.counts == "follows" ? "FOLLOW GOAL" : goal_.counts == "subs" ? "SUB GOAL" : "GOAL";
	QJsonObject ev{{"kind", "hud"}, {"goal_cur", goal_.cur}, {"goal_max", goal_.max}, {"goal_label", label}};
	if (!goal_.latestFollow.isEmpty())
		ev["latest_follow"] = goal_.latestFollow;
	if (!goal_.latestSub.isEmpty())
		ev["latest_sub"] = goal_.latestSub;
	return ev;
}

// Alerts carry goal: "follow" or "sub" when they should move the goal bar.
void Hud::countForGoal(const QJsonObject &event)
{
	const QString kind = event.value("kind").toString();
	QJsonObject ev;
	Goal snap;
	{
		std::lock_guard lk(mu_);
		if (kind == "hud") {
			// Manual edits from the control dock become the new state.
			bool changed = false;
			if (event.value("goal_max").toInt() > 0 && event.contains("goal_cur")) {
				goal_.max = event.value("goal_max").toInt();
				goal_.cur = std::max(0, event.value("goal_cur").toInt());
				changed = true;
			}
			if (!changed)
				return;
			snap = goal_;
		} else if (kind == "alert") {
			const QString what = event.value("goal").toString();
			const QString type = event.value("type").toString();
			const QString user = event.value("user").toString();
			if (what == "follow")
				goal_.latestFollow = user;
			else if ((what == "sub" || type == "gift") && !user.isEmpty())
				goal_.latestSub = user;
			const bool counts = (what == "follow" && goal_.counts != "subs") ||
					    (what == "sub" && goal_.counts != "follows");
			if (counts)
				++goal_.cur;
			if (what.isEmpty() && type != "gift")
				return;
			snap = goal_;
			ev = hudEvent();
		} else {
			return;
		}
	}
	onGoalChanged(snap);
	if (!ev.isEmpty())
		broadcast(ev);
}

void Hud::addListener(Listener l)
{
	std::lock_guard lk(mu_);
	listeners_.push_back(std::move(l));
}

void Hud::broadcast(const QJsonObject &event)
{
	countForGoal(event);
	std::vector<Listener> ls;
	{
		std::lock_guard lk(mu_);
		ls = listeners_;
	}
	for (const auto &l : ls)
		l(event);
	if (event.value("kind").toString() == "chat") {
		std::lock_guard lk(mu_);
		recentChat_.push_back(event);
		while (recentChat_.size() > 40)
			recentChat_.pop_front();
	}
	if (!ctx_)
		return;
	const QByteArray msg = "data: " + QJsonDocument(event).toJson(QJsonDocument::Compact) + "\n\n";
	QMetaObject::invokeMethod(
		ctx_,
		[this, msg] {
			for (QTcpSocket *s : sse_)
				s->write(msg);
		},
		Qt::QueuedConnection);
}

// ---- HTTP ---------------------------------------------------------------

void Hud::onConnection()
{
	while (QTcpSocket *s = server_->nextPendingConnection()) {
		QObject::connect(s, &QTcpSocket::readyRead, ctx_, [this, s] { handle(s); });
		QObject::connect(s, &QTcpSocket::disconnected, ctx_, [this, s] {
			sse_.removeAll(s);
			s->deleteLater();
		});
	}
}

static void reply(QTcpSocket *s, int code, const QByteArray &type, const QByteArray &body)
{
	const QByteArray reason = code == 200 ? "OK" : code == 404 ? "Not Found" : "Bad Request";
	s->write("HTTP/1.1 " + QByteArray::number(code) + " " + reason + "\r\nContent-Type: " + type +
		 "\r\nCache-Control: no-store\r\nAccess-Control-Allow-Origin: *\r\nContent-Length: " +
		 QByteArray::number(body.size()) + "\r\nConnection: close\r\n\r\n" + body);
	s->disconnectFromHost();
}

void Hud::handle(QTcpSocket *s)
{
	QByteArray buf = s->property("buf").toByteArray() + s->readAll();
	const int headerEnd = buf.indexOf("\r\n\r\n");
	if (headerEnd < 0) {
		if (buf.size() > 65536)
			s->abort();
		else
			s->setProperty("buf", buf);
		return;
	}
	const QList<QByteArray> lines = buf.left(headerEnd).split('\n');
	const QList<QByteArray> req = lines.value(0).trimmed().split(' ');
	const QByteArray method = req.value(0);
	const QString path = QString::fromUtf8(req.value(1)).section('?', 0, 0);
	int contentLength = 0;
	for (const QByteArray &l : lines)
		if (l.toLower().startsWith("content-length:"))
			contentLength = l.mid(15).trimmed().toInt();
	const QByteArray body = buf.mid(headerEnd + 4);
	if (body.size() < contentLength) {
		s->setProperty("buf", buf);
		return;
	}
	s->setProperty("buf", QByteArray());

	if (method == "GET" && path == "/stream_events") {
		s->write("HTTP/1.1 200 OK\r\nContent-Type: text/event-stream\r\nCache-Control: no-cache\r\n"
			 "Access-Control-Allow-Origin: *\r\nConnection: keep-alive\r\n\r\n: connected\n\n");
		{
			// Overlays get the current goal and latest names as soon as they load.
			std::lock_guard lk(mu_);
			s->write("data: " + QJsonDocument(hudEvent()).toJson(QJsonDocument::Compact) + "\n\n");
		}
		sse_.append(s);
		return;
	}
	if (method == "GET" && path == "/accounts/status") {
		reply(s, 200, "application/json", QJsonDocument(snapshot()).toJson(QJsonDocument::Compact));
		return;
	}
	if (method == "POST" && path == "/stream_push") {
		broadcast(QJsonDocument::fromJson(body.left(contentLength)).object());
		reply(s, 200, "application/json", "{\"ok\": true}");
		return;
	}
	if (method == "GET" && path.endsWith(".html") && !path.contains("..")) {
		sendOverlay(s, path.mid(1));
		return;
	}
	if (method == "GET" && path == "/") {
		QByteArray html = "<!doctype html><meta charset=utf-8><title>OBS Live Suite overlays</title>"
				  "<body style='font-family:sans-serif;background:#111;color:#eee'><h2>OBS Live Suite overlays</h2><ul>";
		for (const char *o : {"stream_chat.html", "stream_hud.html", "tiktok_stats.html", "streamer_dock.html"})
			html += QByteArray("<li><a style='color:#6cf' href='/") + o + "'>" + o + "</a></li>";
		reply(s, 200, "text/html; charset=utf-8", html + "</ul>");
		return;
	}
	reply(s, 404, "text/plain", "Not Found");
}

void Hud::sendOverlay(QTcpSocket *s, const QString &name)
{
	char *f = obs_module_file(("overlays/" + name).toUtf8().constData());
	QFile file(QString::fromUtf8(f ? f : ""));
	bfree(f);
	if (!file.open(QIODevice::ReadOnly)) {
		reply(s, 404, "text/plain", "Not Found");
		return;
	}
	reply(s, 200, "text/html; charset=utf-8", file.readAll());
}

// ---- Twitch IRC (anonymous, read-only) ---------------------------------------

void Hud::twitchConnect()
{
	const QString chan = acc_.twitch.trimmed().toLower().remove('#');
	if (chan.isEmpty()) {
		setStatus("twitch", "NOT SET", false);
		return;
	}
	if (twitch_)
		twitch_->deleteLater();
	twitch_ = new QSslSocket(ctx_);
	twitchBuf_.clear();
	twitchJoined_ = false;
	setStatus("twitch", "CONNECTING", false);
	QSslSocket *sock = twitch_;
	QObject::connect(sock, &QSslSocket::encrypted, ctx_, [sock, chan] {
		const QString nick = QString("justinfan%1").arg(QRandomGenerator::global()->bounded(10000, 99999));
		sock->write(QString("CAP REQ :twitch.tv/tags twitch.tv/commands\r\nNICK %1\r\nJOIN #%2\r\n").arg(nick, chan).toUtf8());
	});
	QObject::connect(sock, &QSslSocket::readyRead, ctx_, [this, sock] {
		if (sock != twitch_)
			return;
		twitchBuf_ += sock->readAll();
		int nl;
		while ((nl = twitchBuf_.indexOf("\r\n")) >= 0) {
			const QString line = QString::fromUtf8(twitchBuf_.left(nl));
			twitchBuf_.remove(0, nl + 2);
			if (line.startsWith("PING")) {
				sock->write(("PONG" + line.mid(4) + "\r\n").toUtf8());
				continue;
			}
			twitchLine(line);
		}
	});
	QObject::connect(sock, &QSslSocket::disconnected, ctx_, [this, sock] {
		if (sock != twitch_)
			return;
		setStatus("twitch", "RECONNECTING", false);
		twitchRetry_->start(5000);
	});
	QObject::connect(sock, &QSslSocket::errorOccurred, ctx_, [this, sock](QAbstractSocket::SocketError) {
		if (sock != twitch_)
			return;
		hlog("twitch: " + sock->errorString());
		setStatus("twitch", "RECONNECTING", false);
		twitchRetry_->start(5000);
	});
	sock->connectToHostEncrypted("irc.chat.twitch.tv", 6697);
}

void Hud::twitchLine(const QString &raw)
{
	QString rest = raw;
	QMap<QString, QString> tags;
	if (rest.startsWith('@')) {
		const int sp = rest.indexOf(' ');
		if (sp < 0)
			return;
		for (const QString &pair : rest.mid(1, sp - 1).split(';')) {
			const int eq = pair.indexOf('=');
			if (eq > 0)
				tags[pair.left(eq)] = unescapeTag(pair.mid(eq + 1));
		}
		rest = rest.mid(sp + 1);
	}
	QString prefix;
	if (rest.startsWith(':')) {
		const int sp = rest.indexOf(' ');
		if (sp < 0)
			return;
		prefix = rest.mid(1, sp - 1);
		rest = rest.mid(sp + 1);
	}
	QString trailing;
	const int t = rest.indexOf(" :");
	if (t >= 0) {
		trailing = rest.mid(t + 2);
		rest = rest.left(t);
	}
	const QStringList parts = rest.split(' ', Qt::SkipEmptyParts);
	if (parts.isEmpty())
		return;
	const QString cmd = parts[0].toUpper();
	QString user = tags.value("display-name");
	if (user.isEmpty())
		user = prefix.contains('!') ? prefix.section('!', 0, 0) : prefix;
	if (user.isEmpty())
		user = "viewer";

	if (cmd == "JOIN" && !twitchJoined_) {
		twitchJoined_ = true;
		setStatus("twitch", "CONNECTED (#" + acc_.twitch.toLower() + ")", true);
		hlog("twitch: joined #" + acc_.twitch.toLower());
	} else if (cmd == "CLEARMSG") {
		// A moderator deleted one message.
		broadcast({{"kind", "chat_delete"}, {"platform", "twitch"}, {"id", tags.value("target-msg-id")}});
	} else if (cmd == "CLEARCHAT") {
		// Timeout/ban of one user (trailing = login), or the whole chat cleared.
		if (trailing.isEmpty())
			broadcast({{"kind", "chat_clear"}, {"platform", "twitch"}});
		else
			broadcast({{"kind", "chat_clear_user"},
				   {"platform", "twitch"},
				   {"user_id", tags.value("target-user-id")},
				   {"login", trailing}});
	} else if (cmd == "PRIVMSG") {
		QString text = trailing;
		if (text.startsWith("\x01" "ACTION ") && text.endsWith('\x01'))
			text = text.mid(8, text.size() - 9);
		broadcast({{"kind", "chat"},
			   {"platform", "twitch"},
			   {"user", user},
			   {"text", text},
			   {"id", tags.value("id")},
			   {"user_id", tags.value("user-id")},
			   {"login", prefix.section('!', 0, 0)},
			   {"mod", tags.value("mod") == "1" || tags.value("badges").contains("broadcaster")}});
		const int bits = tags.value("bits").toInt();
		if (bits > 0)
			broadcast({{"kind", "alert"},
				   {"platform", "twitch"},
				   {"type", "gift"},
				   {"label", QString("cheered %1 bits on twitch").arg(bits)},
				   {"user", user}});
	} else if (cmd == "USERNOTICE") {
		const QString id = tags.value("msg-id");
		if (id == "sub" || id == "resub") {
			const QString label = id == "resub" ? QString("resubscribed (%1 mo) on twitch")
								      .arg(tags.value("msg-param-cumulative-months", "1"))
							    : QString("subscribed on twitch");
			broadcast({{"kind", "alert"}, {"platform", "twitch"}, {"type", "sub"}, {"label", label}, {"user", user}, {"goal", "sub"}});
		} else if (id == "subgift" || id == "anonsubgift" || id == "submysterygift") {
			broadcast({{"kind", "alert"},
				   {"platform", "twitch"},
				   {"type", "gift"},
				   {"label", "gifted a twitch sub"}, {"goal", "sub"},
				   {"user", user}});
		} else if (id == "raid") {
			const QString n = tags.value("msg-param-viewerCount");
			broadcast({{"kind", "alert"},
				   {"platform", "twitch"},
				   {"type", "follow"},
				   {"label", n.isEmpty() ? QString("raided on twitch") : QString("raided with %1 viewers").arg(n)},
				   {"user", user}});
		}
		if (!trailing.isEmpty())
			broadcast({{"kind", "chat"}, {"platform", "twitch"}, {"user", user}, {"text", trailing}});
	}
}

// ---- YouTube live chat (public, no login) ----------------------------------

void Hud::youtubeWait(const QString &why)
{
	if (!ytTimer_)
		return;
	setStatus("youtube", "WAITING FOR LIVE", false);
	if (!why.isEmpty())
		hlog("youtube: " + why);
	{
		std::lock_guard lk(mu_);
		ytVideo_.clear();
	}
	ytContinuation_.clear();
	ytTimer_->disconnect();
	QObject::connect(ytTimer_, &QTimer::timeout, ctx_, [this] { youtubeCheck(); });
	ytTimer_->start(30000);
}

void Hud::youtubeCheck()
{
	QString h = acc_.youtube.trimmed();
	if (h.isEmpty()) {
		setStatus("youtube", "NOT SET", false);
		return;
	}
	if (!h.startsWith('@'))
		h.prepend('@');
	QNetworkRequest rq(QUrl("https://www.youtube.com/" + h + "/live"));
	rq.setHeader(QNetworkRequest::UserAgentHeader, BROWSER_UA);
	rq.setRawHeader("Accept-Language", "en-US,en;q=0.9");
	QNetworkReply *r = net_->get(rq);
	QObject::connect(r, &QNetworkReply::finished, ctx_, [this, r] {
		r->deleteLater();
		const QString html = QString::fromUtf8(r->readAll());
		if (!html.contains("\"isLiveNow\":true")) {
			youtubeWait({});
			return;
		}
		const auto m = QRegularExpression("\"videoId\":\"([A-Za-z0-9_-]{11})\"").match(html);
		if (!m.hasMatch()) {
			youtubeWait("live, but no video id found");
			return;
		}
		youtubeOpenChat(m.captured(1));
	});
}

void Hud::youtubeOpenChat(const QString &videoId)
{
	QNetworkRequest rq(QUrl("https://www.youtube.com/live_chat?is_popout=1&v=" + videoId));
	rq.setHeader(QNetworkRequest::UserAgentHeader, BROWSER_UA);
	rq.setRawHeader("Accept-Language", "en-US,en;q=0.9");
	QNetworkReply *r = net_->get(rq);
	QObject::connect(r, &QNetworkReply::finished, ctx_, [this, r, videoId] {
		r->deleteLater();
		const QString html = QString::fromUtf8(r->readAll());
		auto grab = [&](const char *re, int from = 0) {
			return QRegularExpression(re).match(html, from).captured(1);
		};
		ytKey_ = grab("\"INNERTUBE_API_KEY\":\"([^\"]+)\"");
		ytVersion_ = grab("\"INNERTUBE_CONTEXT_CLIENT_VERSION\":\"([^\"]+)\"");
		if (ytVersion_.isEmpty())
			ytVersion_ = grab("\"clientVersion\":\"([^\"]+)\"");
		const int at = html.indexOf("liveChatRenderer");
		ytContinuation_ = grab("\"continuation\":\"([^\"]+)\"", at < 0 ? 0 : at);
		if (ytKey_.isEmpty() || ytContinuation_.isEmpty()) {
			youtubeWait("could not open the live chat for " + videoId);
			return;
		}
		setStatus("youtube", "LIVE (" + videoId + ")", true);
		{
			std::lock_guard lk(mu_);
			ytVideo_ = videoId;
		}
		hlog("youtube: live chat open for " + videoId);
		ytFirstBatch_ = true;
		youtubePoll();
	});
}

void Hud::youtubePoll()
{
	QNetworkRequest rq(QUrl("https://www.youtube.com/youtubei/v1/live_chat/get_live_chat?prettyPrint=false&key=" + ytKey_));
	rq.setHeader(QNetworkRequest::UserAgentHeader, BROWSER_UA);
	rq.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
	const QJsonObject body{
		{"context", QJsonObject{{"client", QJsonObject{{"clientName", "WEB"}, {"clientVersion", ytVersion_}, {"hl", "en"}}}}},
		{"continuation", ytContinuation_},
	};
	QNetworkReply *r = net_->post(rq, QJsonDocument(body).toJson(QJsonDocument::Compact));
	QObject::connect(r, &QNetworkReply::finished, ctx_, [this, r] {
		r->deleteLater();
		const QJsonObject lc = QJsonDocument::fromJson(r->readAll())
					       .object()
					       .value("continuationContents")
					       .toObject()
					       .value("liveChatContinuation")
					       .toObject();
		if (lc.isEmpty()) {
			youtubeWait("live chat ended");
			return;
		}
		QList<QJsonObject> events;
		for (const auto &a : lc.value("actions").toArray()) {
			const QJsonObject act = a.toObject();
			if (act.contains("markChatItemAsDeletedAction")) {
				events.append({{"kind", "chat_delete"},
					       {"platform", "youtube"},
					       {"id", act.value("markChatItemAsDeletedAction").toObject().value("targetItemId").toString()}});
				continue;
			}
			if (act.contains("markChatItemsByAuthorAsDeletedAction")) {
				events.append({{"kind", "chat_clear_user"},
					       {"platform", "youtube"},
					       {"user_id", act.value("markChatItemsByAuthorAsDeletedAction")
								   .toObject()
								   .value("externalChannelId")
								   .toString()}});
				continue;
			}
			const QJsonObject item = act.value("addChatItemAction").toObject().value("item").toObject();
			if (item.contains("liveChatTextMessageRenderer")) {
				const QJsonObject m = item.value("liveChatTextMessageRenderer").toObject();
				events.append({{"kind", "chat"},
					       {"platform", "youtube"},
					       {"user", ytAuthor(m)},
					       {"text", youtubeText(m.value("message").toObject())},
					       {"id", m.value("id").toString()},
					       {"user_id", m.value("authorExternalChannelId").toString()}});
			} else if (item.contains("liveChatPaidMessageRenderer")) {
				const QJsonObject m = item.value("liveChatPaidMessageRenderer").toObject();
				const QString amount = m.value("purchaseAmountText").toObject().value("simpleText").toString();
				const QString text = youtubeText(m.value("message").toObject());
				if (!text.isEmpty())
					events.append({{"kind", "chat"}, {"platform", "youtube"}, {"user", ytAuthor(m)}, {"text", text}});
				events.append({{"kind", "alert"},
					       {"platform", "youtube"},
					       {"type", "sub"},
					       {"label", amount + " super chat on youtube"},
					       {"user", ytAuthor(m)}});
			} else if (item.contains("liveChatMembershipItemRenderer")) {
				const QJsonObject m = item.value("liveChatMembershipItemRenderer").toObject();
				events.append({{"kind", "alert"},
					       {"platform", "youtube"},
					       {"type", "sub"},
					       {"label", "new youtube member"}, {"goal", "sub"},
					       {"user", ytAuthor(m)}});
			}
		}
		// The first batch is recent history; show only its tail.
		const int from = ytFirstBatch_ ? std::max<qsizetype>(0, events.size() - 5) : 0;
		ytFirstBatch_ = false;
		for (int i = from; i < events.size(); ++i)
			broadcast(events[i]);

		int timeout = 3000;
		ytContinuation_.clear();
		for (const auto &c : lc.value("continuations").toArray()) {
			const QJsonObject o = c.toObject();
			for (const char *k : {"invalidationContinuationData", "timedContinuationData", "reloadContinuationData"}) {
				const QJsonObject d = o.value(k).toObject();
				if (!d.isEmpty()) {
					ytContinuation_ = d.value("continuation").toString();
					timeout = d.value("timeoutMs").toInt(timeout);
					break;
				}
			}
			if (!ytContinuation_.isEmpty())
				break;
		}
		if (ytContinuation_.isEmpty()) {
			youtubeWait("live chat ended");
			return;
		}
		ytTimer_->disconnect();
		QObject::connect(ytTimer_, &QTimer::timeout, ctx_, [this] { youtubePoll(); });
		ytTimer_->start(std::clamp(timeout, 1000, 10000));
	});
}

// ---- TikTok LIVE chat (your own room, with your session) ---------------------

void Hud::setTikTokRoom(const QString &roomId, const QString &handle)
{
	if (!handle.isEmpty()) {
		std::lock_guard lk(mu_);
		acc_.tiktok = handle;
		QJsonObject o = status_.value("tiktok").toObject();
		o["handle"] = handle;
		status_["tiktok"] = o;
	}
	if (roomId == ttRoom_)
		return;
	ttStop_ = true;
	if (ttThread_.joinable())
		ttThread_.join();
	{
		std::lock_guard lk(mu_);
		ttRoom_ = roomId;
	}
	if (roomId.isEmpty()) {
		setStatus("tiktok", "WAITING FOR LIVE", false);
		return;
	}
	ttStop_ = false;
	ttThread_ = std::thread(&Hud::tiktokRun, this, roomId);
}

void Hud::tiktokRun(QString roomId)
{
	tt::setQuietThisThread(true);
	setStatus("tiktok", "LIVE (@" + acc_.tiktok + ")", true);
	broadcast({{"kind", "chat_clear_tiktok"}});
	hlog("tiktok: reading chat for room " + roomId);

	QString cursor, internalExt;
	qint64 viewers = 0, likes = 0, follows = 0, shares = 0, diamonds = 0;
	QMap<QString, qint64> gifters;
	int failures = 0;
	bool first = true;

	auto sleepMs = [this](int ms) {
		for (int t = 0; t < ms && !ttStop_; t += 100)
			std::this_thread::sleep_for(std::chrono::milliseconds(100));
	};

	while (!ttStop_) {
		int interval = 1000;
		try {
			tt::Params p = {
				{"room_id", roomId},          {"cursor", cursor}, {"internal_ext", internalExt},
				{"resp_content_type", "protobuf"}, {"did_rule", "3"},  {"fetch_rule", "1"},
				{"last_rtt", "0"},             {"live_id", "12"},
			};
			const QByteArray body = api_.requestRaw("GET", "/webcast/im/fetch/", p);
			const Fields res(body);
			if (!res.buf.contains(2) && !res.num.contains(3) && body.size() > 0 && body.front() == '{')
				throw std::runtime_error(("im/fetch answered JSON: " + QString::fromUtf8(body.left(200))).toStdString());

			bool statsDirty = false;
			Pb r(body);
			int f, w;
			while (r.next(f, w)) {
				if (f == 1 && w == 2) {
					const Fields m(r.bytes()); // BaseProtoMessage
					const QString method = m.str(1);
					const QByteArray payload = m.buf.value(2);
					if (first && method != "WebcastRoomUserSeqMessage" && method != "WebcastLikeMessage")
						continue; // skip the backlog on the first fetch
					if (method == "WebcastChatMessage") {
						const Fields c(payload);
						const Fields u(c.buf.value(2));
						broadcast({{"kind", "chat"},
							   {"platform", "tiktok"},
							   {"user", tiktokUser(c.buf.value(2))},
							   {"text", c.str(3)},
							   {"id", QString::number(m.n(3))},
							   {"user_id", QString::number(u.n(1))},
							   {"login", u.str(38)}});
					} else if (method == "WebcastMemberMessage") {
						const Fields mm(payload);
						const Fields u(mm.buf.value(2));
						broadcast({{"kind", "viewer_join"},
							   {"platform", "tiktok"},
							   {"user", tiktokUser(mm.buf.value(2))},
							   {"user_id", QString::number(u.n(1))},
							   {"login", u.str(38)}});
					} else if (method == "WebcastGiftMessage") {
						const Fields gm(payload);
						const Fields gift(gm.buf.value(15));
						const bool combo = gift.n(10) != 0;
						if (combo && gm.n(9) != 1)
							continue; // wait for the end of the combo streak
						const qint64 count = std::max<qint64>(1, gm.n(5));
						QString name = gift.str(16);
						if (name.isEmpty())
							name = gift.str(2);
						if (name.isEmpty())
							name = "a gift";
						const QString user = tiktokUser(gm.buf.value(7));
						const qint64 d = gift.n(12) * count;
						diamonds += d;
						gifters[user] += d;
						statsDirty = true;
						broadcast({{"kind", "alert"},
							   {"platform", "tiktok"},
							   {"type", "gift"},
							   {"label", count > 1 ? QString("sent %1 x%2 on tiktok").arg(name).arg(count)
									       : QString("sent %1 on tiktok").arg(name)},
							   {"user", user},
							   {"diamonds", d}});
					} else if (method == "WebcastSocialMessage") {
						const Fields s(payload);
						const QString user = tiktokUser(s.buf.value(2));
						if (s.n(4) == 1) {
							++follows;
							statsDirty = true;
							broadcast({{"kind", "alert"},
								   {"platform", "tiktok"},
								   {"type", "follow"},
								   {"label", "followed on tiktok"}, {"goal", "follow"},
								   {"user", user}});
						} else if (s.n(4) >= 2) {
							++shares;
							statsDirty = true;
							broadcast({{"kind", "alert"},
								   {"platform", "tiktok"},
								   {"type", "share"},
								   {"label", "shared the LIVE"},
								   {"user", user}});
						}
					} else if (method == "WebcastLikeMessage") {
						const Fields l(payload);
						if (l.n(3) > likes) {
							likes = l.n(3);
							statsDirty = true;
						}
					} else if (method == "WebcastRoomUserSeqMessage") {
						const Fields s(payload);
						if (s.n(3) != viewers) {
							viewers = s.n(3);
							statsDirty = true;
						}
					}
				} else if (f == 2 && w == 2) {
					cursor = QString::fromUtf8(r.bytes());
				} else if (f == 3 && w == 0) {
					interval = int(r.varint());
				} else if (f == 5 && w == 2) {
					internalExt = QString::fromUtf8(r.bytes());
				} else {
					r.skip(w);
				}
			}
			if (statsDirty || first) {
				QString top;
				qint64 topD = 0;
				for (auto it = gifters.begin(); it != gifters.end(); ++it)
					if (it.value() > topD) {
						topD = it.value();
						top = it.key();
					}
				broadcast({{"kind", "tiktok_stats"},
					   {"viewers", viewers},
					   {"likes", likes},
					   {"follows", follows},
					   {"shares", shares},
					   {"diamonds", diamonds},
					   {"top_gifter", top},
					   {"top_gifter_diamonds", topD}});
			}
			if (first)
				hlog(QString("tiktok: chat connected (%1 bytes, next fetch in %2 ms)").arg(body.size()).arg(interval));
			first = false;
			failures = 0;
		} catch (const std::exception &e) {
			if (++failures <= 3 || failures % 30 == 0)
				api_.log(QString("TikTok chat: %1").arg(e.what()));
			interval = std::min(10000, 2000 * failures);
		}
		sleepMs(std::clamp(interval, 500, 10000));
	}
	hlog("tiktok: chat reader stopped");
}
