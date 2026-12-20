#pragma once
// Small blocking HTTP helper on libcurl. Call from worker threads only.

#include <QByteArray>
#include <QString>
#include <QStringList>

namespace http {

struct Response {
	long status = 0;   // 0 when the request never got an answer
	QByteArray body;
	QString error;     // network error text, if any
	bool ok() const { return status >= 200 && status < 300; }
};

Response request(const char *method, const QString &url, const QStringList &headers = {},
		 const QByteArray &body = {}, long timeoutSec = 20);

QString formEncode(const QList<QPair<QString, QString>> &fields);

} // namespace http
