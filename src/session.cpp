#include "session.hpp"

#include <obs.hpp>
#include <obs-websocket-api.h>

#include <QDateTime>
#include <QJsonDocument>

#include <chrono>

namespace vcanvas {

namespace {
QJsonObject request(const char *requestType, const QJsonObject &data, QString *error)
{
	OBSDataAutoRelease req = obs_data_create();
	obs_data_set_string(req, "vendorName", "aitum-vertical-canvas");
	obs_data_set_string(req, "requestType", requestType);
	OBSDataAutoRelease rd = obs_data_create_from_json(QJsonDocument(data).toJson(QJsonDocument::Compact).constData());
	obs_data_set_obj(req, "requestData", rd);

	obs_websocket_request_response *resp = obs_websocket_call_request("CallVendorRequest", req);
	if (!resp) {
		if (error)
			*error = "obs-websocket is not available";
		return {};
	}
	QJsonObject out;
	if (resp->status_code != 100) {
		if (error)
			*error = QString("Vertical Canvas did not answer (%1%2)")
					 .arg(resp->status_code)
					 .arg(resp->comment ? QString(": ") + resp->comment : QString());
	} else if (resp->response_data) {
		out = QJsonDocument::fromJson(resp->response_data).object().value("responseData").toObject();
		if (!out.value("success").toBool() && error)
			*error = out.value("error").toString("Vertical Canvas refused the request");
	}
	obs_websocket_request_response_free(resp);
	return out;
}
} // namespace

Status status()
{
	Status s;
	const QJsonObject r = request("status", {}, &s.error);
	s.ok = r.value("success").toBool();
	s.streaming = r.value("streaming").toBool();
	return s;
}

bool call(const char *requestType, const QJsonObject &data, QString *error)
{
	QString err;
	const QJsonObject r = request(requestType, data, &err);
	if (error)
		*error = err;
	return r.value("success").toBool();
}

} // namespace vcanvas

LiveSession::~LiveSession()
{
	shutdown();
}

const char *LiveSession::stateName(State s)
{
	switch (s) {
	case State::Idle:
		return "idle";
	case State::Creating:
		return "creating";
	case State::Preparing:
		return "preparing";
	case State::Live:
		return "LIVE";
	case State::Ending:
		return "ending";
	case State::Ended:
		return "ended";
	case State::Error:
		return "error";
	}
	return "";
}

bool LiveSession::busy() const
{
	std::lock_guard lk(mu_);
	return snap_.state == State::Creating || snap_.state == State::Preparing || snap_.state == State::Live ||
	       snap_.state == State::Ending;
}

LiveSession::Snapshot LiveSession::snapshot() const
{
	std::lock_guard lk(mu_);
	return snap_;
}

void LiveSession::set(State s, const QString &error)
{
	{
		std::lock_guard lk(mu_);
		snap_.state = s;
		if (s == State::Live)
			snap_.startedAtMs = QDateTime::currentMSecsSinceEpoch();
		if (s == State::Creating) {
			snap_.error.clear();
			snap_.room = {};
			snap_.startedAtMs = 0;
		}
		if (!error.isEmpty())
			snap_.error = error;
	}
	onChange();
}

bool LiveSession::waitStop(int ms)
{
	std::unique_lock lk(mu_);
	return cv_.wait_for(lk, std::chrono::milliseconds(ms), [this] { return stop_; });
}

void LiveSession::goLive(const QString &title, const QString &topicId, bool vertical)
{
	if (busy())
		return;
	if (worker_.joinable())
		worker_.join();
	{
		std::lock_guard lk(mu_);
		stop_ = false;
	}
	set(State::Creating);
	worker_ = std::thread(&LiveSession::run, this, title, topicId, vertical);
}

void LiveSession::endLive()
{
	{
		std::lock_guard lk(mu_);
		stop_ = true;
	}
	cv_.notify_all();
}

void LiveSession::shutdown()
{
	endLive();
	if (worker_.joinable())
		worker_.join();
}

void LiveSession::finishRoom()
{
	tt::Room room;
	{
		std::lock_guard lk(mu_);
		room = snap_.room;
	}
	if (!room.valid())
		return;
	try {
		const int code = api_.ping(tt::RoomFinish, room);
		log(QString("finish ping: status_code %1").arg(code));
	} catch (const std::exception &e) {
		log(QString("finish ping failed: %1; TikTok ends the room when pings stop").arg(e.what()));
	}
}

void LiveSession::run(QString title, QString topicId, bool vertical)
{
	tt::Room room;
	bool canvasStarted = false;
	try {
		const vcanvas::Status st = vcanvas::status();
		if (!st.ok)
			throw std::runtime_error(
				(st.error.isEmpty() ? QString("The Vertical Canvas plugin did not answer; is it installed?")
						    : st.error)
					.toStdString());
		if (st.streaming)
			throw std::runtime_error("The Vertical Canvas is already streaming; stop it first");

		room = api_.createRoom(title, topicId, vertical);
		if (!room.valid())
			throw std::runtime_error("TikTok created the room but sent no RTMP push URL OBS can use");
		{
			std::lock_guard lk(mu_);
			snap_.room = room;
		}
		log(QString("room %1 created, server %2 key %3").arg(room.roomId, room.push.server, tt::maskKey(room.push.key)));
		set(State::Preparing);

		QString err;
		if (!vcanvas::call("update_stream_server", {{"stream_server", room.push.server}, {"index", 0}}, &err) ||
		    !vcanvas::call("update_stream_key", {{"stream_key", room.push.key}, {"index", 0}}, &err) ||
		    !vcanvas::call("start_streaming", {}, &err))
			throw std::runtime_error(("Could not start the Vertical Canvas stream: " + err).toStdString());
		canvasStarted = true;
		log("Vertical Canvas: server and key set on its first stream output, stream started");
	} catch (const std::exception &e) {
		log(QString("error: %1").arg(e.what()));
		if (room.valid())
			finishRoom();
		set(State::Error, e.what());
		return;
	}

	using clock = std::chrono::steady_clock;
	const auto started = clock::now();
	auto lastPing = clock::time_point{};
	auto lastStatus = clock::now();
	bool warned = false;
	bool fromCanvas = false;
	int pingFailures = 0;

	for (;;) {
		const auto now = clock::now();
		const State state = snapshot().state;

		if (now - lastStatus >= std::chrono::seconds(2)) {
			lastStatus = now;
			const vcanvas::Status st = vcanvas::status();
			if (st.ok && st.streaming && state == State::Preparing) {
				log("Vertical Canvas stream is active");
				set(State::Live);
				lastPing = {};
			} else if (st.ok && !st.streaming && state == State::Live) {
				log("Vertical Canvas stopped streaming; ending the LIVE");
				fromCanvas = true;
				break;
			} else if (st.ok && !st.streaming && state == State::Preparing && !warned &&
				   now - started > std::chrono::seconds(15)) {
				warned = true;
				log("warning: the Vertical Canvas has not started streaming. Open the Vertical Canvas settings and "
				    "make sure it has a stream output.");
			}
		}

		if (now - lastPing >= std::chrono::seconds(5)) {
			lastPing = now;
			try {
				const int code = api_.ping(snapshot().state == State::Live ? tt::RoomLiving : tt::RoomPrepare, room);
				pingFailures = 0;
				if (code == tt::PingRoomHasFinished || code == tt::PingRoomFinishedByOtherDevice) {
					log(QString("TikTok says the room has finished (status_code %1)").arg(code));
					vcanvas::call("stop_streaming");
					set(State::Ended, code == tt::PingRoomFinishedByOtherDevice ? "Ended from another device"
												  : QString());
					return;
				}
				if (code != 0 && code != tt::PingRoomIsLiving)
					log(QString("ping: status_code %1").arg(code));
			} catch (const std::exception &e) {
				log(QString("ping failed (%1): %2").arg(++pingFailures).arg(e.what()));
			}
		}

		if (waitStop(500))
			break;
	}

	set(State::Ending);
	if (canvasStarted && !fromCanvas)
		vcanvas::call("stop_streaming");
	finishRoom();
	set(State::Ended);
}
