#pragma once
// "Live Chat" dock: Twitch, YouTube and TikTok chat in one feed, viewer
// counts, a viewer list, replying, and moderation (click a name).

#include "hud.hpp"
#include "twitch.hpp"
#include "youtube.hpp"

#include <QJsonObject>
#include <QWidget>

#include <deque>
#include <functional>

class QLabel;
class QLineEdit;
class QComboBox;
class QListWidget;
class QPushButton;
class QTextBrowser;
class QTimer;

struct ChatDockEnv {
	Hud *hud = nullptr;
	TwitchApi *twitch = nullptr;
	std::function<QString()> twitchChannel; // from the overlay settings
	std::function<void()> saveTwitch;       // persist TwitchApi::save()
	YouTubeApi *youtube = nullptr;
	std::function<void()> saveYouTube;      // persist YouTubeApi::save()
	tt::Api *tiktok = nullptr;              // the TikTok dock's logged-in session
	std::function<QString()> tiktokRoom;    // our LIVE's room id, or empty when not LIVE
};

class ChatDock : public QWidget {
public:
	ChatDock(QWidget *parent, ChatDockEnv env);

private:
	struct Msg {
		QString platform, user, login, userId, id, text;
		bool deleted = false, system = false;
	};

	void onEvent(const QJsonObject &ev);
	void addMsg(const Msg &m);
	void rerender();
	QString html(const Msg &m, int index) const;
	void openMenu(const Msg &m);
	void pollCounts();
	void send();
	void note(const QString &text);
	void renderCounts();
	void renderAccount();
	void refreshViewers();
	void twitchLogin();
	void runTwitch(const QString &what, std::function<TwitchApi::Result()> fn);
	void youtubeLogin();
	void runYouTube(const QString &what, std::function<YouTubeApi::Result()> fn);
	void runTikTok(const QString &what, std::function<void(tt::Api *, const QString &room)> fn);
	void updateTargets();
	bool tiktokReady() const;

	ChatDockEnv env_;
	std::deque<Msg> msgs_;
	QTextBrowser *feed_;
	QLineEdit *input_;
	QComboBox *target_;
	QLabel *counts_, *accountLbl_, *viewersLbl_;
	QWidget *accountsBox_, *viewersBox_;
	QLineEdit *clientId_;
	QPushButton *loginBtn_, *logoutBtn_;
	QListWidget *viewers_;
	QTimer *countsTimer_, *validateTimer_;
	int twitchViewers_ = -1, tiktokViewers_ = -1;
	bool twitchLive_ = false;
	std::deque<std::pair<QString, QString>> tiktokJoins_; // name, login
	QString replyToId_;
	bool loginBusy_ = false;

	QLineEdit *ytClientId_, *ytSecret_;
	QLabel *ytLbl_;
	QPushButton *ytLoginBtn_, *ytLogoutBtn_;
	bool ytLoginBusy_ = false;
	int youtubeViewers_ = -1;
	int tick_ = 0;
	QString lastTtRoom_;
};
