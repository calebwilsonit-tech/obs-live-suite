// OBS Live Suite: a TikTok LIVE dock that streams from the Aitum Vertical
// Canvas, plus the chat/alerts HUD server for the stream overlays.

#include "session.hpp"
#include "hud.hpp"
#include "chatdock.hpp"

#include <obs-module.h>
#include <obs-frontend-api.h>
#include <obs.hpp>
#include <util/platform.h>

#include <QRegularExpression>
#include <QSpinBox>

#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFormLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QLineEdit>
#include <QMainWindow>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QTimer>
#include <QVBoxLayout>

#include <curl/curl.h>

#include <memory>
#include <thread>

OBS_DECLARE_MODULE()
OBS_MODULE_USE_DEFAULT_LOCALE("obs-live-suite", "en-US")

MODULE_EXPORT const char *obs_module_description(void)
{
	return "TikTok LIVE from the Vertical Canvas, and the chat/alerts HUD server";
}

namespace {

QString configPath(const char *file)
{
	char *p = obs_module_config_path(file);
	QString s = QString::fromUtf8(p);
	bfree(p);
	return s;
}

QJsonObject readJson(const QString &path)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
		return {};
	return QJsonDocument::fromJson(f.readAll()).object();
}

void writeJson(const QString &path, const QJsonObject &o, bool secret = false)
{
	QDir().mkpath(QFileInfo(path).absolutePath());
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
		return;
	if (secret)
		f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
	f.write(QJsonDocument(o).toJson());
}

struct Plugin {
	tt::Api api;
	std::unique_ptr<LiveSession> session;
	std::unique_ptr<Hud> hud;
	TwitchApi twitch;
	YouTubeApi youtube;
	QJsonObject settings;
};
Plugin *g = nullptr;

// The goal count and latest names survive OBS restarts. UI thread only.
void saveGoal(const Hud::Goal &goal)
{
	g->settings["goal"] = goal.max;
	g->settings["goalCounts"] = goal.counts;
	g->settings["goalCur"] = goal.cur;
	g->settings["latestFollow"] = goal.latestFollow;
	g->settings["latestSub"] = goal.latestSub;
	writeJson(configPath("settings.json"), g->settings);
}

Hud::Goal loadGoal()
{
	Hud::Goal goal;
	goal.max = g->settings.value("goal").toInt(g->settings.value("followGoal").toInt(50));
	goal.counts = g->settings.value("goalCounts").toString("follows+subs");
	goal.cur = g->settings.value("goalCur").toInt(0);
	goal.latestFollow = g->settings.value("latestFollow").toString();
	goal.latestSub = g->settings.value("latestSub").toString();
	return goal;
}

Hud::Accounts hudAccounts()
{
	return {g->settings.value("twitch").toString(), g->settings.value("youtube").toString(),
		g->settings.value("tiktok").toString()};
}

// Old overlays pointed at the stream-deck daemon's HUD on port 4456; point
// the chat and HUD browser sources at this plugin's server instead.
void migrateOverlayUrls()
{
	const int port = g->hud ? g->hud->port() : 0;
	if (!port)
		return;
	obs_enum_sources(
		[](void *param, obs_source_t *src) {
			if (strcmp(obs_source_get_unversioned_id(src), "browser_source") != 0)
				return true;
			const int port = *static_cast<int *>(param);
			OBSDataAutoRelease s = obs_source_get_settings(src);
			QString url = QString::fromUtf8(obs_data_get_string(s, "url"));
			static const QRegularExpression re("^http://127\\.0\\.0\\.1:4456/(stream_chat|stream_hud|tiktok_stats)\\.html");
			if (!re.match(url).hasMatch())
				return true;
			url.replace("127.0.0.1:4456", QString("127.0.0.1:%1").arg(port));
			OBSDataAutoRelease upd = obs_data_create();
			obs_data_set_string(upd, "url", url.toUtf8().constData());
			obs_source_update(src, upd);
			blog(LOG_INFO, "[obs-live-suite] pointed '%s' at %s", obs_source_get_name(src), url.toUtf8().constData());
			return true;
		},
		const_cast<int *>(&port));
}

// Adds the TikTok stats/goal overlay to the vertical TikTok scenes, under
// TikTok's own top bar.
QString addTikTokOverlay()
{
	const int port = g->hud ? g->hud->port() : 0;
	if (!port)
		return "The HUD server is not running";
	const QString url = QString("http://127.0.0.1:%1/tiktok_stats.html?goal=%2")
				    .arg(port)
				    .arg(g->settings.value("followGoal").toInt(50));
	const char *name = "TikTok: Stats & Goals";
	OBSSourceAutoRelease src = obs_get_source_by_name(name);
	if (!src) {
		OBSDataAutoRelease s = obs_data_create();
		obs_data_set_string(s, "url", url.toUtf8().constData());
		obs_data_set_int(s, "width", 1080);
		obs_data_set_int(s, "height", 300);
		obs_data_set_bool(s, "shutdown", false);
		src = obs_source_create("browser_source", name, s, nullptr);
	}
	QStringList added, missing;
	for (const char *sceneName : {"TikTok: Studio Cam", "TikTok: Gameplay + Cam"}) {
		OBSSourceAutoRelease sceneSrc = obs_get_source_by_name(sceneName);
		obs_scene_t *scene = sceneSrc ? obs_scene_from_source(sceneSrc) : nullptr;
		if (!scene) {
			missing << sceneName;
			continue;
		}
		if (obs_scene_find_source(scene, name)) {
			added << QString(sceneName) + " (already there)";
			continue;
		}
		obs_sceneitem_t *item = obs_scene_add(scene, src);
		vec2 pos{0.0f, 150.0f};
		obs_sceneitem_set_pos(item, &pos);
		added << sceneName;
	}
	QString msg = added.isEmpty() ? QString() : "Added to: " + added.join(", ") + ".";
	if (!missing.isEmpty())
		msg += (msg.isEmpty() ? "" : " ") + QString("Not found: ") + missing.join(", ") + ".";
	return msg;
}

class TikTokDock : public QWidget {
public:
	explicit TikTokDock(QWidget *parent) : QWidget(parent)
	{
		// Compact by default: title, Go LIVE and one status line. Account,
		// goal and overlay settings fold out under the gear.
		auto *root = new QVBoxLayout(this);
		root->setContentsMargins(4, 4, 4, 4);
		root->setSpacing(3);
		setMinimumWidth(160);

		auto *top = new QHBoxLayout;
		top->setSpacing(3);
		title_ = new QLineEdit(g->settings.value("title").toString());
		title_->setPlaceholderText("LIVE title");
		goBtn_ = new QPushButton("Go LIVE");
		gearBtn_ = new QPushButton(QString::fromUtf8("\u2699"));
		gearBtn_->setCheckable(true);
		gearBtn_->setFixedWidth(28);
		gearBtn_->setToolTip("Account, goal and overlays");
		top->addWidget(title_, 1);
		top->addWidget(goBtn_);
		top->addWidget(gearBtn_);
		root->addLayout(top);

		stateLbl_ = new QLabel;
		stateLbl_->setStyleSheet("font-size: 11px;");
		stateLbl_->setWordWrap(true);
		root->addWidget(stateLbl_);

		settingsBox_ = new QWidget;
		auto *sf = new QFormLayout(settingsBox_);
		sf->setContentsMargins(0, 2, 0, 0);
		sf->setVerticalSpacing(3);
		sf->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);

		accountLbl_ = new QLabel("Not logged in");
		accountLbl_->setWordWrap(true);
		accessLbl_ = new QLabel;
		accessLbl_->setWordWrap(true);
		accessLbl_->setStyleSheet("font-size: 11px; color: gray;");
		sf->addRow(accountLbl_);
		sf->addRow(accessLbl_);
		auto *ab = new QHBoxLayout;
		loginBtn_ = new QPushButton("Log in");
		refreshBtn_ = new QPushButton("Refresh");
		logoutBtn_ = new QPushButton("Log out");
		ab->addWidget(loginBtn_);
		ab->addWidget(refreshBtn_);
		ab->addWidget(logoutBtn_);
		sf->addRow(ab);

		topic_ = new QComboBox;
		topic_->addItem("No topic", QString());
		vertical_ = new QCheckBox("Portrait LIVE");
		vertical_->setChecked(g->settings.value("vertical").toBool(true));
		sf->addRow("Topic", topic_);
		sf->addRow(vertical_);

		const Hud::Goal startGoal = g->hud->goal();
		goal_ = new QSpinBox;
		goal_->setRange(1, 1000000);
		goal_->setValue(startGoal.max);
		goal_->setToolTip("Follows and subs from every platform count toward it automatically");
		goalCounts_ = new QComboBox;
		goalCounts_->addItem("Follows + subs", "follows+subs");
		goalCounts_->addItem("Follows", "follows");
		goalCounts_->addItem("Subs", "subs");
		goalCounts_->setCurrentIndex(std::max(0, goalCounts_->findData(startGoal.counts)));
		auto *gr = new QHBoxLayout;
		gr->addWidget(goal_, 1);
		gr->addWidget(goalCounts_, 1);
		sf->addRow("Goal", gr);
		auto *gr2 = new QHBoxLayout;
		goalNow_ = new QLabel;
		goalNow_->setStyleSheet("font-size: 11px;");
		auto *goalReset = new QPushButton("Reset count");
		gr2->addWidget(goalNow_, 1);
		gr2->addWidget(goalReset);
		sf->addRow(gr2);

		twitch_ = new QLineEdit(g->settings.value("twitch").toString());
		youtube_ = new QLineEdit(g->settings.value("youtube").toString());
		youtube_->setPlaceholderText("@handle");
		sf->addRow("Twitch", twitch_);
		sf->addRow("YouTube", youtube_);
		auto *hb = new QHBoxLayout;
		auto *applyHud = new QPushButton("Apply chat");
		auto *addOverlay = new QPushButton("Add TikTok overlay");
		addOverlay->setToolTip("Adds viewers, likes, goal and top gifter to the vertical TikTok scenes");
		hb->addWidget(applyHud);
		hb->addWidget(addOverlay);
		sf->addRow(hb);
		const int port = g->hud ? g->hud->port() : 0;
		hudLbl_ = new QLabel(port ? QString("Overlays: <a href='http://127.0.0.1:%1/'>127.0.0.1:%1</a>").arg(port)
					  : QString("Overlay server is not running (port in use?)"));
		hudLbl_->setOpenExternalLinks(true);
		hudLbl_->setWordWrap(true);
		hudLbl_->setStyleSheet("font-size: 11px;");
		sf->addRow(hudLbl_);
		auto *lb = new QHBoxLayout;
		auto *logToggle = new QPushButton("Show log");
		logToggle->setCheckable(true);
		auto *copyLog = new QPushButton("Copy log");
		lb->addWidget(logToggle);
		lb->addWidget(copyLog);
		sf->addRow(lb);
		settingsBox_->setVisible(false);
		root->addWidget(settingsBox_);

		log_ = new QPlainTextEdit;
		log_->setReadOnly(true);
		log_->setMaximumBlockCount(500);
		log_->setVisible(false);
		root->addWidget(log_, 1);
		root->addStretch();

		connect(gearBtn_, &QPushButton::toggled, this, [this](bool on) { settingsBox_->setVisible(on); });
		connect(logToggle, &QPushButton::toggled, this, [this, logToggle](bool on) {
			log_->setVisible(on);
			logToggle->setText(on ? "Hide log" : "Show log");
		});
		connect(copyLog, &QPushButton::clicked, this,
			[this] { QApplication::clipboard()->setText(log_->toPlainText()); });

		auto applyGoal = [this](bool reset) {
			Hud::Goal goal = g->hud->goal();
			goal.max = goal_->value();
			goal.counts = goalCounts_->currentData().toString();
			if (reset)
				goal.cur = 0;
			g->hud->setGoal(goal);
			saveGoal(goal);
			render();
		};
		connect(goal_, &QSpinBox::valueChanged, this, [applyGoal] { applyGoal(false); });
		connect(goalCounts_, &QComboBox::currentIndexChanged, this, [applyGoal] { applyGoal(false); });
		connect(goalReset, &QPushButton::clicked, this, [applyGoal] { applyGoal(true); });

		connect(applyHud, &QPushButton::clicked, this, [this] {
			g->settings["twitch"] = twitch_->text().trimmed();
			g->settings["youtube"] = youtube_->text().trimmed();
			writeJson(configPath("settings.json"), g->settings);
			const int p = g->hud->port() ? g->hud->port() : g->settings.value("hudPort").toInt(4457);
			g->hud->stop();
			g->hud->start(p, hudAccounts());
			addLog("chat settings applied");
		});
		connect(addOverlay, &QPushButton::clicked, this, [this] {
			const QString r = addTikTokOverlay();
			addLog(r);
			hudLbl_->setText(hudLbl_->text().section("<br>", 0, 0) + "<br>" + r.toHtmlEscaped());
		});
		connect(loginBtn_, &QPushButton::clicked, this, [this] { login(); });
		connect(logoutBtn_, &QPushButton::clicked, this, [this] { logout(); });
		connect(refreshBtn_, &QPushButton::clicked, this, [this] { refresh(); });
		connect(goBtn_, &QPushButton::clicked, this, [this] { goOrEnd(); });
		connect(title_, &QLineEdit::editingFinished, this, [this] { saveSettings(); });
		connect(vertical_, &QCheckBox::toggled, this, [this] { saveSettings(); });
		connect(topic_, &QComboBox::currentIndexChanged, this, [this] { saveSettings(); });

		g->api.log = [self = QPointer<TikTokDock>(this)](const QString &m) { post(self, [self, m] { self->addLog(m); }); };
		g->session->log = g->api.log;
		g->session->onChange = [self = QPointer<TikTokDock>(this)] { post(self, [self] { self->render(); }); };

		ticker_ = new QTimer(this);
		ticker_->setInterval(1000);
		connect(ticker_, &QTimer::timeout, this, [this] { render(); });
		ticker_->start();

		render();
		if (g->api.hasSession())
			refresh();
	}

	~TikTokDock() override
	{
		if (g) {
			g->api.log = [](const QString &) {};
			g->session->log = g->api.log;
			g->session->onChange = [] {};
		}
	}

private:
	template<typename F> static void post(const QPointer<TikTokDock> &self, F &&f)
	{
		if (!self)
			return;
		QMetaObject::invokeMethod(self.data(), std::forward<F>(f), Qt::QueuedConnection);
	}

	void addLog(const QString &m)
	{
		log_->appendPlainText(QDateTime::currentDateTime().toString("HH:mm:ss ") + m);
		blog(LOG_INFO, "[obs-live-suite] %s", m.toUtf8().constData());
	}

	void saveSettings()
	{
		g->settings["title"] = title_->text();
		g->settings["vertical"] = vertical_->isChecked();
		if (topic_->currentIndex() >= 0)
			g->settings["topicId"] = topic_->currentData().toString();
		writeJson(configPath("settings.json"), g->settings);
	}

	void render()
	{
		const auto s = g->session->snapshot();
		const bool busy = g->session->busy();
		const bool loggedIn = g->api.hasSession();

		loginBtn_->setEnabled(!loginProc_ && !busy);
		loginBtn_->setText(loggedIn ? "Log in again" : "Log in");
		logoutBtn_->setEnabled(loggedIn && !busy);
		refreshBtn_->setEnabled(loggedIn && !busy && !refreshing_);
		title_->setEnabled(!busy);
		topic_->setEnabled(!busy);
		vertical_->setEnabled(!busy);

		using S = LiveSession::State;
		goBtn_->setEnabled(loggedIn && s.state != S::Creating && s.state != S::Ending);
		const bool canEnd = s.state == S::Preparing || s.state == S::Live;
		goBtn_->setText(canEnd ? "End LIVE" : "Go LIVE");
		goBtn_->setStyleSheet(s.state == S::Live ? "background:#fe2c55;color:white;font-weight:bold;"
							 : "font-weight:bold;");

		QString text;
		switch (s.state) {
		case S::Idle:
			text = loggedIn ? "Ready." : "Log in to go LIVE.";
			break;
		case S::Creating:
			text = "Creating the LIVE…";
			break;
		case S::Preparing:
			text = "PREPARING: waiting for the Vertical Canvas stream…";
			break;
		case S::Live: {
			const qint64 secs = (QDateTime::currentMSecsSinceEpoch() - s.startedAtMs) / 1000;
			text = QString("● LIVE  %1:%2:%3")
				       .arg(secs / 3600)
				       .arg((secs / 60) % 60, 2, 10, QChar('0'))
				       .arg(secs % 60, 2, 10, QChar('0'));
			if (!s.room.ownerHandle.isEmpty())
				text += "  tiktok.com/@" + s.room.ownerHandle + "/live";
			break;
		}
		case S::Ending:
			text = "Ending the LIVE…";
			break;
		case S::Ended:
			text = s.error.isEmpty() ? "LIVE ended." : "LIVE ended: " + s.error;
			break;
		case S::Error:
			text = "Error: " + s.error;
			break;
		}
		stateLbl_->setText(text);
		if (g->hud) {
			const Hud::Goal goal = g->hud->goal();
			goalNow_->setText(QString("Now %1 / %2").arg(goal.cur).arg(goal.max));
		}
		if (g->hud)
			g->hud->setTikTokRoom(s.state == S::Live ? s.room.pingRoomId : QString(), s.room.ownerHandle);
	}

	void goOrEnd()
	{
		using S = LiveSession::State;
		const auto st = g->session->snapshot().state;
		if (st == S::Preparing || st == S::Live) {
			g->session->endLive();
			return;
		}
		saveSettings();
		g->session->goLive(title_->text().trimmed(), topic_->currentData().toString(), vertical_->isChecked());
	}

	void refresh()
	{
		if (refreshing_ || g->session->busy())
			return;
		refreshing_ = true;
		render();
		const QString override_ = g->settings.value("webcastHost").toString();
		std::thread([self = QPointer<TikTokDock>(this), override_] {
			QString account, access;
			std::vector<tt::Topic> topics;
			try {
				const tt::Account a = g->api.accountInfo();
				account = a.nickname + (a.username.isEmpty() ? QString() : "  (@" + a.username + ")");
			} catch (const std::exception &e) {
				account = "Logged in (account info failed)";
				g->api.log(QString("account info: %1").arg(e.what()));
			}
			try {
				const QJsonObject body = g->api.detectWebcastHost(override_);
				const int code = body.value("status_code").toInt();
				access = code == 0 ? "LIVE access: ready" : "LIVE access: " + tt::apiMessage(body);
				topics = tt::extractTopics(body);
				if (code == 0) {
					try {
						for (const auto &t : tt::extractTopics(g->api.hashtags())) {
							bool dup = false;
							for (const auto &x : topics)
								dup = dup || x.id == t.id;
							if (!dup)
								topics.push_back(t);
						}
					} catch (const std::exception &e) {
						g->api.log(QString("topic list: %1").arg(e.what()));
					}
					try {
						const QJsonObject d = g->api.studioPermission().value("data").toObject();
						const bool studio =
							d.value("live_scenario").toObject().value("enable_live_studio").toBool();
						access += studio ? "\nLIVE Studio access: granted" : "\nLIVE Studio access: not granted";
					} catch (const std::exception &e) {
						g->api.log(QString("LIVE Studio permission: %1").arg(e.what()));
					}
				}
			} catch (const std::exception &e) {
				access = QString("LIVE access: %1").arg(e.what());
			}
			post(self, [self, account, access, topics] {
				self->refreshing_ = false;
				self->accountLbl_->setText(account);
				self->accessLbl_->setText(access);
				const QString keep = g->settings.value("topicId").toString();
				self->topic_->blockSignals(true);
				self->topic_->clear();
				self->topic_->addItem("No topic", QString());
				for (const auto &t : topics)
					self->topic_->addItem(t.title, t.id);
				const int idx = self->topic_->findData(keep);
				self->topic_->setCurrentIndex(idx < 0 ? 0 : idx);
				self->topic_->blockSignals(false);
				self->render();
			});
		}).detach();
	}

	void login()
	{
		if (loginProc_)
			return;
#ifdef _WIN32
		char *bin = obs_module_file("login-helper/obs-tiktok-login.exe");
#else
		char *bin = obs_module_file("login-helper/obs-tiktok-login");
#endif
		const QString program = QString::fromUtf8(bin ? bin : "");
		bfree(bin);
		if (program.isEmpty() || !QFile::exists(program)) {
			addLog("error: the login helper is missing from the plugin's data folder");
			return;
		}
		loginProc_ = new QProcess(this);
		loginProc_->setProgram(program);
#ifdef _WIN32
		loginProc_->setArguments({"--profile=" + configPath("login-profile")});
#else
		loginProc_->setArguments({"--profile=" + configPath("login-profile"), "--ozone-platform-hint=auto"});
#endif
		connect(loginProc_, &QProcess::finished, this, [this](int, QProcess::ExitStatus) {
			const QByteArray out = loginProc_->readAllStandardOutput();
			loginProc_->deleteLater();
			loginProc_ = nullptr;
			QJsonObject result;
			for (const QByteArray &line : out.split('\n')) {
				const QJsonDocument d = QJsonDocument::fromJson(line.trimmed());
				if (d.isObject())
					result = d.object();
			}
			const QJsonArray cookies = result.value("cookies").toArray();
			if (cookies.isEmpty()) {
				addLog("login window closed without a TikTok session");
				render();
				return;
			}
			writeJson(configPath("tiktok-session.json"), result, true);
			loadCookies(cookies);
			addLog("TikTok session received");
			render();
			refresh();
		});
		addLog("opening the TikTok login window");
		loginProc_->start();
		render();
	}

	void logout()
	{
		QFile::remove(configPath("tiktok-session.json"));
		QDir(configPath("login-profile")).removeRecursively();
		g->api.cookies.clear();
		g->api.forgetSelf();
		accountLbl_->setText("Not logged in");
		accessLbl_->clear();
		addLog("logged out; the saved TikTok session was deleted");
		render();
	}

public:
	static void loadCookies(const QJsonArray &arr)
	{
		g->api.cookies.clear();
		g->api.forgetSelf();
		for (const auto &v : arr) {
			const QJsonObject c = v.toObject();
			g->api.cookies.push_back({c.value("name").toString(), c.value("value").toString()});
		}
	}

private:
	QLabel *accountLbl_, *accessLbl_, *stateLbl_;
	QPushButton *loginBtn_, *logoutBtn_, *refreshBtn_, *goBtn_;
	QLineEdit *title_;
	QComboBox *topic_;
	QCheckBox *vertical_;
	QLineEdit *twitch_, *youtube_;
	QSpinBox *goal_;
	QComboBox *goalCounts_;
	QLabel *goalNow_;
	QPushButton *gearBtn_;
	QWidget *settingsBox_;
	QLabel *hudLbl_;
	QPlainTextEdit *log_;
	QTimer *ticker_;
	QProcess *loginProc_ = nullptr;
	bool refreshing_ = false;
};

void onFrontendEvent(enum obs_frontend_event event, void *)
{
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING && g)
		migrateOverlayUrls();
	if (event == OBS_FRONTEND_EVENT_EXIT && g) {
		// Tell TikTok the LIVE is over before OBS goes away.
		g->session->onChange = [] {};
		g->session->shutdown();
	}
}

} // namespace

bool obs_module_load(void)
{
	curl_global_init(CURL_GLOBAL_DEFAULT);
	g = new Plugin;
	g->settings = readJson(configPath("settings.json"));
	TikTokDock::loadCookies(readJson(configPath("tiktok-session.json")).value("cookies").toArray());
	g->session = std::make_unique<LiveSession>(g->api);

	g->hud = std::make_unique<Hud>(g->api);
	g->hud->start(g->settings.value("hudPort").toInt(4457), hudAccounts());
	g->hud->setGoal(loadGoal());
	g->hud->onGoalChanged = [](const Hud::Goal &goal) {
		QMetaObject::invokeMethod(
			qApp,
			[goal] {
				if (g)
					saveGoal(goal);
			},
			Qt::QueuedConnection);
	};

	auto *main = static_cast<QMainWindow *>(obs_frontend_get_main_window());
	obs_frontend_add_dock_by_id("obs-live-suite-tiktok", "TikTok LIVE", new TikTokDock(main));

	g->twitch.load(readJson(configPath("twitch-auth.json")));
	ChatDockEnv env;
	env.hud = g->hud.get();
	env.twitch = &g->twitch;
	env.twitchChannel = [] { return g->settings.value("twitch").toString(); };
	env.saveTwitch = [] { writeJson(configPath("twitch-auth.json"), g->twitch.save(), true); };
	g->youtube.load(readJson(configPath("youtube-auth.json")));
	env.youtube = &g->youtube;
	env.saveYouTube = [] { writeJson(configPath("youtube-auth.json"), g->youtube.save(), true); };
	env.tiktok = &g->api;
	env.tiktokRoom = [] {
		const LiveSession::Snapshot s = g->session->snapshot();
		return s.state == LiveSession::State::Live ? s.room.roomId : QString();
	};
	obs_frontend_add_dock_by_id("obs-live-suite-chat", "Live Chat", new ChatDock(main, env));
	obs_frontend_add_event_callback(onFrontendEvent, nullptr);
	blog(LOG_INFO, "[obs-live-suite] loaded");
	return true;
}

void obs_module_unload(void)
{
	obs_frontend_remove_event_callback(onFrontendEvent, nullptr);
	if (g) {
		g->session->shutdown();
		if (g->hud)
			g->hud->stop();
		delete g;
		g = nullptr;
	}
	curl_global_cleanup();
}
