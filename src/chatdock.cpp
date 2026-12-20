#include "chatdock.hpp"

#include <obs-module.h>

#include <QApplication>
#include <QClipboard>
#include <QComboBox>
#include <QCursor>
#include <QDesktopServices>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QScrollBar>
#include <QStandardItemModel>
#include <QTextBrowser>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>

#include <map>
#include <thread>

namespace {

const int MAX_MSGS = 300;

QString color(const QString &platform)
{
	if (platform == "twitch")
		return "#a970ff";
	if (platform == "youtube")
		return "#ff4e45";
	if (platform == "tiktok")
		return "#25f4ee";
	return "#999999";
}

QString tag(const QString &platform)
{
	if (platform == "twitch")
		return "TW";
	if (platform == "youtube")
		return "YT";
	if (platform == "tiktok")
		return "TT";
	return "--";
}

template<typename W, typename F> void post(const QPointer<W> &w, F &&f)
{
	if (w)
		QMetaObject::invokeMethod(w.data(), std::forward<F>(f), Qt::QueuedConnection);
}

} // namespace

ChatDock::ChatDock(QWidget *parent, ChatDockEnv env) : QWidget(parent), env_(std::move(env))
{
	auto *root = new QVBoxLayout(this);
	root->setContentsMargins(4, 4, 4, 4);
	root->setSpacing(3);
	setMinimumWidth(180);

	auto *top = new QHBoxLayout;
	counts_ = new QLabel;
	counts_->setTextFormat(Qt::RichText);
	counts_->setStyleSheet("font-size: 11px;");
	auto *viewersBtn = new QPushButton("Viewers");
	viewersBtn->setCheckable(true);
	auto *accountsBtn = new QPushButton("Accounts");
	accountsBtn->setCheckable(true);
	top->addWidget(counts_, 1);
	top->addWidget(viewersBtn);
	top->addWidget(accountsBtn);
	root->addLayout(top);

	// Accounts: Twitch login for sending and moderating.
	accountsBox_ = new QWidget;
	auto *af = new QFormLayout(accountsBox_);
	af->setContentsMargins(0, 0, 0, 0);
	af->setVerticalSpacing(3);
	clientId_ = new QLineEdit(env_.twitch->clientId());
	clientId_->setPlaceholderText("from dev.twitch.tv/console/apps");
	af->addRow("Twitch app Client ID", clientId_);
	accountLbl_ = new QLabel;
	accountLbl_->setWordWrap(true);
	accountLbl_->setTextFormat(Qt::RichText);
	accountLbl_->setOpenExternalLinks(true);
	accountLbl_->setStyleSheet("font-size: 11px;");
	af->addRow(accountLbl_);
	auto *ab = new QHBoxLayout;
	loginBtn_ = new QPushButton("Log in to Twitch");
	logoutBtn_ = new QPushButton("Log out");
	ab->addWidget(loginBtn_);
	ab->addWidget(logoutBtn_);
	af->addRow(ab);
	ytClientId_ = new QLineEdit(env_.youtube->clientId());
	ytClientId_->setPlaceholderText("...apps.googleusercontent.com");
	ytSecret_ = new QLineEdit(env_.youtube->clientSecret());
	ytSecret_->setEchoMode(QLineEdit::Password);
	af->addRow("YouTube client ID", ytClientId_);
	af->addRow("YouTube client secret", ytSecret_);
	ytLbl_ = new QLabel;
	ytLbl_->setWordWrap(true);
	ytLbl_->setTextFormat(Qt::RichText);
	ytLbl_->setOpenExternalLinks(true);
	ytLbl_->setStyleSheet("font-size: 11px;");
	af->addRow(ytLbl_);
	auto *yb = new QHBoxLayout;
	ytLoginBtn_ = new QPushButton("Log in to YouTube");
	ytLogoutBtn_ = new QPushButton("Log out");
	yb->addWidget(ytLoginBtn_);
	yb->addWidget(ytLogoutBtn_);
	af->addRow(yb);
	auto *help = new QLabel("TikTok: chat shows here now; replying and moderating there come next.");
	help->setWordWrap(true);
	help->setStyleSheet("font-size: 11px; color: gray;");
	af->addRow(help);
	accountsBox_->setVisible(false);
	root->addWidget(accountsBox_);

	// Viewers: Twitch chatters and TikTok viewers as they join.
	viewersBox_ = new QWidget;
	auto *vl = new QVBoxLayout(viewersBox_);
	vl->setContentsMargins(0, 0, 0, 0);
	viewersLbl_ = new QLabel;
	viewersLbl_->setStyleSheet("font-size: 11px;");
	viewers_ = new QListWidget;
	viewers_->setMaximumHeight(160);
	viewers_->setContextMenuPolicy(Qt::CustomContextMenu);
	vl->addWidget(viewersLbl_);
	vl->addWidget(viewers_);
	viewersBox_->setVisible(false);
	root->addWidget(viewersBox_);

	feed_ = new QTextBrowser;
	feed_->setOpenLinks(false);
	feed_->setStyleSheet("QTextBrowser { font-size: 12px; }");
	root->addWidget(feed_, 1);

	auto *bottom = new QHBoxLayout;
	target_ = new QComboBox;
	target_->addItem("Twitch", "twitch");
	target_->addItem("YouTube", "youtube");
	target_->addItem("TikTok", "tiktok");
	target_->addItem("All", "all");
	input_ = new QLineEdit;
	input_->setPlaceholderText("Send a message");
	auto *sendBtn = new QPushButton("Send");
	bottom->addWidget(target_);
	bottom->addWidget(input_, 1);
	bottom->addWidget(sendBtn);
	root->addLayout(bottom);

	connect(viewersBtn, &QPushButton::toggled, this, [this](bool on) {
		viewersBox_->setVisible(on);
		if (on)
			refreshViewers();
	});
	connect(accountsBtn, &QPushButton::toggled, this, [this](bool on) { accountsBox_->setVisible(on); });
	connect(clientId_, &QLineEdit::editingFinished, this, [this] {
		if (clientId_->text().trimmed() == env_.twitch->clientId())
			return;
		env_.twitch->setClientId(clientId_->text().trimmed());
		env_.saveTwitch();
		renderAccount();
	});
	connect(loginBtn_, &QPushButton::clicked, this, [this] { twitchLogin(); });
	auto saveYtClient = [this] {
		const QString id = ytClientId_->text().trimmed(), secret = ytSecret_->text().trimmed();
		if (id == env_.youtube->clientId() && secret == env_.youtube->clientSecret())
			return;
		env_.youtube->setClient(id, secret);
		env_.saveYouTube();
		renderAccount();
	};
	connect(ytClientId_, &QLineEdit::editingFinished, this, saveYtClient);
	connect(ytSecret_, &QLineEdit::editingFinished, this, saveYtClient);
	connect(ytLoginBtn_, &QPushButton::clicked, this, [this] { youtubeLogin(); });
	connect(ytLogoutBtn_, &QPushButton::clicked, this, [this] {
		std::thread([this, self = QPointer<ChatDock>(this)] {
			env_.youtube->logout();
			post(self, [self] {
				self->env_.saveYouTube();
				self->renderAccount();
				self->note("Logged out of YouTube");
			});
		}).detach();
	});
	connect(logoutBtn_, &QPushButton::clicked, this, [this] {
		std::thread([this, self = QPointer<ChatDock>(this)] {
			env_.twitch->logout();
			post(self, [self] {
				self->env_.saveTwitch();
				self->renderAccount();
				self->note("Logged out of Twitch");
			});
		}).detach();
	});
	connect(input_, &QLineEdit::returnPressed, this, [this] { send(); });
	connect(sendBtn, &QPushButton::clicked, this, [this] { send(); });
	connect(feed_, &QTextBrowser::anchorClicked, this, [this](const QUrl &u) {
		const int idx = u.path().toInt();
		if (u.scheme() == "msg" && idx >= 0 && idx < int(msgs_.size()))
			openMenu(msgs_[size_t(idx)]);
	});
	connect(viewers_, &QListWidget::customContextMenuRequested, this, [this](const QPoint &p) {
		QListWidgetItem *it = viewers_->itemAt(p);
		if (!it || it->data(Qt::UserRole + 1).toString() != "twitch")
			return;
		Msg m;
		m.platform = "twitch";
		m.user = it->text();
		m.userId = it->data(Qt::UserRole).toString();
		openMenu(m);
	});

	const QPointer<ChatDock> self(this);
	env_.hud->addListener([self](const QJsonObject &ev) { post(self, [self, ev] { self->onEvent(ev); }); });

	env_.twitch->setChannel(env_.twitchChannel());
	countsTimer_ = new QTimer(this);
	countsTimer_->setInterval(30000);
	connect(countsTimer_, &QTimer::timeout, this, [this] { pollCounts(); });
	countsTimer_->start();

	// The TikTok target follows the TikTok dock: enabled while it is LIVE.
	auto *ttTimer = new QTimer(this);
	ttTimer->setInterval(2000);
	connect(ttTimer, &QTimer::timeout, this, [this] {
		const QString room = env_.tiktokRoom();
		if (room != lastTtRoom_) {
			lastTtRoom_ = room;
			updateTargets();
		}
	});
	ttTimer->start();

	// Twitch requires apps to validate tokens at startup and hourly.
	validateTimer_ = new QTimer(this);
	validateTimer_->setInterval(3600 * 1000);
	auto validate = [this] {
		if (!env_.twitch->loggedIn())
			return;
		std::thread([this, self = QPointer<ChatDock>(this)] {
			QString err;
			const bool ok = env_.twitch->validate(&err);
			post(self, [self, ok, err] {
				self->env_.saveTwitch();
				self->renderAccount();
				if (!ok)
					self->note("Twitch login expired; log in again under Accounts");
				else
					self->pollCounts();
			});
		}).detach();
	};
	connect(validateTimer_, &QTimer::timeout, this, validate);
	validateTimer_->start();
	validate();

	renderCounts();
	renderAccount();
}

void ChatDock::note(const QString &text)
{
	Msg m;
	m.system = true;
	m.text = text;
	addMsg(m);
}

void ChatDock::onEvent(const QJsonObject &ev)
{
	const QString kind = ev.value("kind").toString();
	const QString platform = ev.value("platform").toString();
	if (kind == "chat") {
		Msg m;
		m.platform = platform;
		m.user = ev.value("user").toString();
		m.login = ev.value("login").toString();
		m.userId = ev.value("user_id").toString();
		m.id = ev.value("id").toString();
		m.text = ev.value("text").toString();
		addMsg(m);
	} else if (kind == "alert") {
		Msg m;
		m.platform = platform;
		m.system = true;
		m.text = ev.value("user").toString() + " " + ev.value("label").toString();
		addMsg(m);
	} else if (kind == "chat_delete") {
		const QString id = ev.value("id").toString();
		for (auto &m : msgs_)
			if (m.platform == platform && m.id == id)
				m.deleted = true;
		rerender();
	} else if (kind == "chat_clear_user") {
		const QString uid = ev.value("user_id").toString();
		for (auto &m : msgs_)
			if (m.platform == platform && !uid.isEmpty() && m.userId == uid)
				m.deleted = true;
		rerender();
	} else if (kind == "tiktok_stats") {
		tiktokViewers_ = ev.value("viewers").toInt();
		renderCounts();
	} else if (kind == "viewer_join" && platform == "tiktok") {
		tiktokJoins_.emplace_front(ev.value("user").toString(), ev.value("login").toString());
		while (tiktokJoins_.size() > 100)
			tiktokJoins_.pop_back();
		if (viewersBox_->isVisible())
			refreshViewers();
	}
}

QString ChatDock::html(const Msg &m, int index) const
{
	const QString c = color(m.platform);
	if (m.system)
		return QString("<div style='color:#c9a227;margin:1px 0'>%1%2</div>")
			.arg(m.platform.isEmpty() ? QString() : QString("<b style='color:%1'>%2</b> ").arg(c, tag(m.platform)))
			.arg(m.text.toHtmlEscaped());
	QString body = m.text.toHtmlEscaped();
	if (m.deleted)
		body = "<s style='color:gray'>" + body + "</s>";
	return QString("<div style='margin:1px 0'><b style='color:%1'>%2</b> "
		       "<a href='msg:%3' style='color:%1;text-decoration:none;font-weight:bold'>%4</a>: %5</div>")
		.arg(c, tag(m.platform))
		.arg(index)
		.arg(m.user.toHtmlEscaped(), body);
}

void ChatDock::addMsg(const Msg &m)
{
	msgs_.push_back(m);
	if (msgs_.size() > MAX_MSGS) {
		msgs_.pop_front();
		rerender(); // indexes in the links moved
		return;
	}
	QScrollBar *sb = feed_->verticalScrollBar();
	const bool atBottom = sb->value() >= sb->maximum() - 4;
	feed_->append(html(m, int(msgs_.size()) - 1));
	if (atBottom)
		sb->setValue(sb->maximum());
}

void ChatDock::rerender()
{
	QScrollBar *sb = feed_->verticalScrollBar();
	const bool atBottom = sb->value() >= sb->maximum() - 4;
	const int keep = sb->value();
	QString all;
	for (int i = 0; i < int(msgs_.size()); ++i)
		all += html(msgs_[size_t(i)], i);
	feed_->setHtml(all);
	sb->setValue(atBottom ? sb->maximum() : keep);
}

void ChatDock::pollCounts()
{
	if (viewersBox_->isVisible())
		refreshViewers();
	env_.youtube->setVideo(env_.hud->youtubeVideo());
	if (env_.youtube->video().isEmpty()) {
		youtubeViewers_ = -1;
		renderCounts();
	} else if (env_.youtube->loggedIn() && (tick_++ % 2 == 0)) { // about once a minute: 1 quota unit
		std::thread([this, self = QPointer<ChatDock>(this)] {
			const int n = env_.youtube->viewerCount();
			post(self, [self, n] {
				self->youtubeViewers_ = n;
				self->renderCounts();
			});
		}).detach();
	}
	if (!env_.twitch->loggedIn())
		return;
	std::thread([this, self = QPointer<ChatDock>(this)] {
		bool live = false;
		const int n = env_.twitch->viewerCount(&live);
		post(self, [self, n, live] {
			self->twitchViewers_ = n;
			self->twitchLive_ = live;
			self->renderCounts();
		});
	}).detach();
}

void ChatDock::openMenu(const Msg &msg)
{
	const Msg m = msg; // the feed may change while the menu is open
	const bool tw = m.platform == "twitch", yt = m.platform == "youtube", tk = m.platform == "tiktok";
	const bool twIn = env_.twitch->loggedIn(), ytIn = env_.youtube->loggedIn(), tkIn = tiktokReady();
	const bool canMod = !m.userId.isEmpty() && ((tw && twIn) || (yt && ytIn) || (tk && tkIn));

	QMenu menu(this);
	auto *title = menu.addAction(QString("%1 (%2)").arg(m.user, tag(m.platform)));
	title->setEnabled(false);
	menu.addSeparator();
	QAction *reply = menu.addAction("Reply");
	reply->setEnabled((tw && twIn) || (yt && ytIn) || (tk && tkIn));
	QAction *del = menu.addAction("Delete message");
	del->setEnabled(!tk && canMod && !m.deleted && (tw ? !m.id.isEmpty() : !m.text.isEmpty()));

	// TikTok mutes (its own choices, in seconds); Twitch/YouTube time out.
	struct Duration {
		const char *label;
		int secs;
	};
	static const Duration timeouts[] = {{"1 minute", 60}, {"10 minutes", 600}, {"1 hour", 3600}, {"1 day", 86400}};
	static const Duration mutes[] = {{"5 seconds", 5}, {"30 seconds", 30}, {"1 minute", 60}, {"5 minutes", 300},
					 {"For the rest of this LIVE", 0}};
	QMenu *to = menu.addMenu(tk ? "Mute" : "Timeout");
	to->setEnabled(canMod);
	std::map<QAction *, int> durations;
	if (tk)
		for (const auto &d : mutes)
			durations[to->addAction(d.label)] = d.secs;
	else
		for (const auto &d : timeouts)
			durations[to->addAction(d.label)] = d.secs;
	QAction *unmute = nullptr;
	if (tk) {
		unmute = menu.addAction("Unmute");
		unmute->setEnabled(canMod);
	}
	QAction *ban = menu.addAction(tk ? "Block from this LIVE" : "Ban");
	ban->setEnabled(canMod);
	QAction *unban = menu.addAction(tk ? "Unblock" : "Unban");
	unban->setEnabled(canMod);
	QAction *mod = menu.addAction("Make moderator");
	mod->setEnabled(canMod);
	QAction *unmod = nullptr;
	if (tk) {
		unmod = menu.addAction("Remove moderator");
		unmod->setEnabled(canMod);
	}
	menu.addSeparator();
	QAction *copy = menu.addAction("Copy name");
	if (tk && !tkIn) {
		menu.addAction(env_.tiktok->hasSession() ? "Go LIVE from the TikTok LIVE dock to moderate"
							 : "Log in from the TikTok LIVE dock to moderate")
			->setEnabled(false);
	} else if (tk) {
		menu.addAction("TikTok has no comment delete for hosts")->setEnabled(false);
	} else if (tw && !twIn) {
		menu.addAction("Log in to Twitch under Accounts to moderate")->setEnabled(false);
	} else if (yt && !ytIn) {
		menu.addAction("Log in to YouTube under Accounts to moderate")->setEnabled(false);
	} else if (yt) {
		menu.addAction("YouTube quota: delete 55, timeout/ban 200 of 10,000 a day")->setEnabled(false);
	}

	QAction *a = menu.exec(QCursor::pos());
	if (!a)
		return;
	const QString uid = m.userId, name = m.user, mid = m.id, text = m.text;
	TwitchApi *twitch = env_.twitch;
	YouTubeApi *youtube = env_.youtube;
	auto run = [&](const QString &what, std::function<TwitchApi::Result()> t, std::function<YouTubeApi::Result()> y,
		       std::function<void(tt::Api *, const QString &)> k) {
		if (tw)
			runTwitch(what, std::move(t));
		else if (yt)
			runYouTube(what, std::move(y));
		else if (tk && k)
			runTikTok(what, std::move(k));
	};
	if (a == reply) {
		replyToId_ = tw ? mid : QString();
		target_->setCurrentIndex(target_->findData(m.platform));
		input_->setText(yt ? "@" + name + " " : tk ? "@" + (m.login.isEmpty() ? name : m.login) + " " : QString());
		input_->setPlaceholderText("Reply to " + name);
		input_->setFocus();
	} else if (a == del) {
		run("Deleted message from " + name, [twitch, mid] { return twitch->deleteMessage(mid); },
		    [youtube, uid, text] { return youtube->deleteMessage(uid, text); }, {});
	} else if (auto it = durations.find(a); it != durations.end()) {
		const int secs = it->second;
		const QString what = tk ? (secs ? QString("Muted %1 for %2").arg(name, a->text())
						: QString("Muted %1 for the rest of this LIVE").arg(name))
					: QString("Timed out %1 for %2").arg(name, a->text());
		run(what, [twitch, uid, secs] { return twitch->ban(uid, secs, {}); },
		    [youtube, uid, secs] { return youtube->ban(uid, secs); },
		    [uid, secs](tt::Api *api, const QString &room) { api->mute(room, uid, secs); });
	} else if (unmute && a == unmute) {
		runTikTok("Unmuted " + name, [uid](tt::Api *api, const QString &room) { api->unmute(room, uid); });
	} else if (a == ban) {
		run((tk ? "Blocked " : "Banned ") + name, [twitch, uid] { return twitch->ban(uid, 0, {}); },
		    [youtube, uid] { return youtube->ban(uid, 0); },
		    [uid](tt::Api *api, const QString &room) { api->block(room, uid); });
	} else if (a == unban) {
		run((tk ? "Unblocked " : "Unbanned ") + name, [twitch, uid] { return twitch->unban(uid); },
		    [youtube, uid] { return youtube->unban(uid); },
		    [uid](tt::Api *api, const QString &room) { api->unblock(room, uid); });
	} else if (a == mod) {
		run("Made " + name + " a moderator", [twitch, uid] { return twitch->addModerator(uid); },
		    [youtube, uid] { return youtube->addModerator(uid); },
		    [uid](tt::Api *api, const QString &room) { api->setModerator(room, uid, true); });
	} else if (unmod && a == unmod) {
		runTikTok("Removed " + name + " as a moderator",
			  [uid](tt::Api *api, const QString &room) { api->setModerator(room, uid, false); });
	} else if (a == copy) {
		QApplication::clipboard()->setText(m.login.isEmpty() ? name : m.login);
	}
}

void ChatDock::runTikTok(const QString &what, std::function<void(tt::Api *, const QString &room)> fn)
{
	const QString room = env_.tiktokRoom();
	if (room.isEmpty()) {
		note("TikTok: the LIVE has ended");
		return;
	}
	std::thread([self = QPointer<ChatDock>(this), api = env_.tiktok, room, what, fn] {
		QString err;
		try {
			fn(api, room);
		} catch (const std::exception &e) {
			err = e.what();
		}
		post(self, [self, what, err] { self->note(err.isEmpty() ? what : "TikTok: " + err); });
	}).detach();
}

void ChatDock::runTwitch(const QString &what, std::function<TwitchApi::Result()> fn)
{
	std::thread([self = QPointer<ChatDock>(this), what, fn] {
		const TwitchApi::Result r = fn();
		post(self, [self, what, r] { self->note(r.ok ? what : "Twitch: " + r.error); });
	}).detach();
}

void ChatDock::runYouTube(const QString &what, std::function<YouTubeApi::Result()> fn)
{
	std::thread([self = QPointer<ChatDock>(this), what, fn] {
		const YouTubeApi::Result r = fn();
		post(self, [self, what, r] { self->note(r.ok ? what : "YouTube: " + r.error); });
	}).detach();
}

void ChatDock::send()
{
	const QString text = input_->text().trimmed();
	if (text.isEmpty())
		return;
	const QString target = target_->currentData().toString();
	const bool toTwitch = target == "twitch" || target == "all";
	const bool toYouTube = target == "youtube" || target == "all";
	const bool toTikTok = target == "tiktok" || target == "all";
	if (target == "tiktok" && !tiktokReady()) {
		note(env_.tiktok->hasSession() ? "TikTok: go LIVE from the TikTok LIVE dock to send messages"
					       : "TikTok: log in from the TikTok LIVE dock to send messages");
		return;
	}
	if (toTwitch && !env_.twitch->loggedIn() && target == "twitch") {
		note("Log in to Twitch under Accounts to send messages");
		return;
	}
	if (toYouTube && !env_.youtube->loggedIn() && target == "youtube") {
		note("Log in to YouTube under Accounts to send messages");
		return;
	}
	const QString replyTo = replyToId_;
	replyToId_.clear();
	input_->clear();
	input_->setPlaceholderText("Send a message");
	TwitchApi *twitch = env_.twitch;
	YouTubeApi *youtube = env_.youtube;
	if (toTwitch && twitch->loggedIn())
		std::thread([self = QPointer<ChatDock>(this), twitch, text, replyTo] {
			const TwitchApi::Result r = twitch->sendMessage(text, replyTo);
			if (!r.ok)
				post(self, [self, r] { self->note("Twitch: " + r.error); });
		}).detach();
	if (toTikTok && tiktokReady()) {
		tt::Api *tiktok = env_.tiktok;
		const QString room = env_.tiktokRoom();
		std::thread([self = QPointer<ChatDock>(this), tiktok, room, text] {
			try {
				tiktok->sendChat(room, text);
			} catch (const std::exception &e) {
				const QString err = e.what();
				post(self, [self, err] { self->note("TikTok: " + err); });
			}
		}).detach();
	}
	if (toYouTube && youtube->loggedIn())
		std::thread([self = QPointer<ChatDock>(this), youtube, text] {
			const YouTubeApi::Result r = youtube->sendMessage(text);
			if (!r.ok)
				post(self, [self, r] { self->note("YouTube: " + r.error); });
		}).detach();
}

void ChatDock::renderCounts()
{
	auto part = [](const QString &platform, int n, bool show) {
		return QString("<b style='color:%1'>%2</b> %3").arg(color(platform), tag(platform), show && n >= 0 ? QString::number(n) : "–");
	};
	int total = 0;
	for (int n : {twitchLive_ ? twitchViewers_ : -1, youtubeViewers_, tiktokViewers_})
		if (n > 0)
			total += n;
	counts_->setText(part("twitch", twitchViewers_, twitchLive_) + " &nbsp;" +
			 part("youtube", youtubeViewers_, youtubeViewers_ >= 0) + " &nbsp;" +
			 part("tiktok", tiktokViewers_, tiktokViewers_ >= 0) + QString(" &nbsp;<b>Σ</b> %1").arg(total));
}

void ChatDock::updateTargets()
{
	auto *m = qobject_cast<QStandardItemModel *>(target_->model());
	if (!m)
		return;
	const bool tw = env_.twitch->loggedIn(), yt = env_.youtube->loggedIn(), tk = tiktokReady();
	m->item(0)->setEnabled(tw);
	m->item(1)->setEnabled(yt);
	m->item(2)->setEnabled(tk);
	m->item(3)->setEnabled(int(tw) + int(yt) + int(tk) >= 2);
	if (!m->item(target_->currentIndex())->isEnabled())
		target_->setCurrentIndex(tw ? 0 : yt ? 1 : tk ? 2 : 0);
}

bool ChatDock::tiktokReady() const
{
	return env_.tiktok && env_.tiktokRoom && env_.tiktok->hasSession() && !env_.tiktokRoom().isEmpty();
}

void ChatDock::renderAccount()
{
	const bool in = env_.twitch->loggedIn();
	loginBtn_->setEnabled(!loginBusy_);
	loginBtn_->setText(in ? "Log in again" : "Log in to Twitch");
	logoutBtn_->setEnabled(in);
	if (!loginBusy_) {
		if (env_.twitch->clientId().isEmpty())
			accountLbl_->setText("To send and moderate on Twitch, register a free app at "
					     "<a href='https://dev.twitch.tv/console/apps/create'>dev.twitch.tv</a> "
					     "(Category: Chat Bot, Client Type: Public, OAuth Redirect URL: https://localhost), "
					     "then paste its Client ID above.");
		else if (in)
			accountLbl_->setText(QString("Twitch: logged in as <b>%1</b>").arg(env_.twitch->login().toHtmlEscaped()));
		else
			accountLbl_->setText("Twitch: not logged in");
	}

	const bool yin = env_.youtube->loggedIn();
	ytLoginBtn_->setEnabled(!ytLoginBusy_);
	ytLoginBtn_->setText(yin ? "Log in again" : "Log in to YouTube");
	ytLogoutBtn_->setEnabled(yin);
	if (!ytLoginBusy_) {
		if (env_.youtube->clientId().isEmpty() || env_.youtube->clientSecret().isEmpty())
			ytLbl_->setText("To send and moderate on YouTube: in <a href='https://console.cloud.google.com/'>Google "
					"Cloud Console</a>, enable the YouTube Data API v3, set up the OAuth consent screen, and "
					"create an OAuth client of type <b>TVs and Limited Input devices</b>. Paste its ID and "
					"secret above.");
		else if (yin)
			ytLbl_->setText(QString("YouTube: logged in%1")
						.arg(env_.youtube->channelTitle().isEmpty()
							     ? QString()
							     : " as <b>" + env_.youtube->channelTitle().toHtmlEscaped() + "</b>"));
		else
			ytLbl_->setText("YouTube: not logged in");
	}
	updateTargets();
}

void ChatDock::youtubeLogin()
{
	env_.youtube->setClient(ytClientId_->text().trimmed(), ytSecret_->text().trimmed());
	env_.saveYouTube();
	ytLoginBusy_ = true;
	renderAccount();
	ytLbl_->setText("Asking Google for a login code…");
	YouTubeApi *api = env_.youtube;
	std::thread([self = QPointer<ChatDock>(this), api] {
		const YouTubeApi::DeviceCode d = api->startLogin();
		if (!d.error.isEmpty()) {
			post(self, [self, d] {
				self->ytLoginBusy_ = false;
				self->renderAccount();
				self->ytLbl_->setText("YouTube login failed: " + d.error.toHtmlEscaped());
			});
			return;
		}
		post(self, [self, d] {
			self->ytLbl_->setText(QString("Your browser opened %1. Enter the code <b style='font-size:14px'>%2</b> "
						      "and allow access with your YouTube channel's Google account.")
						      .arg(d.verificationUrl.toHtmlEscaped(), d.userCode.toHtmlEscaped()));
			QDesktopServices::openUrl(QUrl(d.verificationUrl));
		});
		int interval = d.interval;
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(d.expiresIn);
		QString err, outcome;
		while (std::chrono::steady_clock::now() < deadline) {
			std::this_thread::sleep_for(std::chrono::seconds(interval));
			if (!self)
				return;
			const auto p = api->pollLogin(d.deviceCode, &interval, &err);
			if (p == YouTubeApi::Poll::Pending)
				continue;
			outcome = p == YouTubeApi::Poll::Done      ? QString()
				  : p == YouTubeApi::Poll::Denied  ? QString("You declined the login on Google")
				  : p == YouTubeApi::Poll::Expired ? QString("The login code expired; try again")
								   : "YouTube login failed: " + err;
			break;
		}
		post(self, [self, outcome] {
			self->ytLoginBusy_ = false;
			self->env_.saveYouTube();
			self->renderAccount();
			if (!outcome.isEmpty())
				self->ytLbl_->setText(outcome.toHtmlEscaped());
			else
				self->note("Logged in to YouTube" + (self->env_.youtube->channelTitle().isEmpty()
									     ? QString()
									     : " as " + self->env_.youtube->channelTitle()));
			self->pollCounts();
		});
	}).detach();
}

void ChatDock::twitchLogin()
{
	env_.twitch->setClientId(clientId_->text().trimmed());
	env_.twitch->setChannel(env_.twitchChannel());
	env_.saveTwitch();
	loginBusy_ = true;
	renderAccount();
	accountLbl_->setText("Asking Twitch for a login code…");
	TwitchApi *api = env_.twitch;
	std::thread([self = QPointer<ChatDock>(this), api] {
		const TwitchApi::DeviceCode d = api->startLogin();
		if (!d.error.isEmpty()) {
			post(self, [self, d] {
				self->loginBusy_ = false;
				self->renderAccount();
				self->accountLbl_->setText("Twitch login failed: " + d.error.toHtmlEscaped());
			});
			return;
		}
		post(self, [self, d] {
			self->accountLbl_->setText(QString("Your browser opened twitch.tv/activate. Check that the code there is "
							   "<b style='font-size:14px'>%1</b>, then click Authorize.")
							   .arg(d.userCode.toHtmlEscaped()));
			QDesktopServices::openUrl(QUrl(d.verificationUri));
		});
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(d.expiresIn);
		QString err, outcome;
		while (std::chrono::steady_clock::now() < deadline) {
			std::this_thread::sleep_for(std::chrono::seconds(d.interval));
			if (!self)
				return;
			const auto p = api->pollLogin(d.deviceCode, &err);
			if (p == TwitchApi::Poll::Pending)
				continue;
			outcome = p == TwitchApi::Poll::Done      ? QString()
				  : p == TwitchApi::Poll::Denied  ? QString("You declined the login on Twitch")
				  : p == TwitchApi::Poll::Expired ? QString("The login code expired; try again")
								  : "Twitch login failed: " + err;
			break;
		}
		post(self, [self, outcome] {
			self->loginBusy_ = false;
			self->env_.saveTwitch();
			self->renderAccount();
			if (!outcome.isEmpty())
				self->accountLbl_->setText(outcome.toHtmlEscaped());
			else
				self->note("Logged in to Twitch as " + self->env_.twitch->login());
			self->pollCounts();
		});
	}).detach();
}

void ChatDock::refreshViewers()
{
	auto fill = [this](const QList<TwitchApi::Chatter> &tw, int twTotal, const QString &err) {
		viewers_->clear();
		for (const auto &c : tw) {
			auto *it = new QListWidgetItem(c.name.isEmpty() ? c.login : c.name);
			it->setForeground(QColor(color("twitch")));
			it->setData(Qt::UserRole, c.id);
			it->setData(Qt::UserRole + 1, "twitch");
			viewers_->addItem(it);
		}
		for (const auto &[name, login] : tiktokJoins_) {
			auto *it = new QListWidgetItem(name);
			it->setForeground(QColor(color("tiktok")));
			it->setToolTip(login.isEmpty() ? QString() : "@" + login);
			it->setData(Qt::UserRole + 1, "tiktok");
			viewers_->addItem(it);
		}
		QString t = QString("Twitch chatters: %1").arg(twTotal >= 0 ? QString::number(twTotal) : QString("log in to see"));
		if (!err.isEmpty())
			t += " (" + err + ")";
		t += QString(" · TikTok joined: %1 · YouTube doesn't share names").arg(tiktokJoins_.size());
		viewersLbl_->setText(t);
	};
	if (!env_.twitch->loggedIn()) {
		fill({}, -1, {});
		return;
	}
	TwitchApi *api = env_.twitch;
	std::thread([self = QPointer<ChatDock>(this), api, fill] {
		int total = 0;
		QString err;
		const auto list = api->chatters(&total, &err);
		post(self, [fill, list, total, err] { fill(list, total, err); });
	}).detach();
}
