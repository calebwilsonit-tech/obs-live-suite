#include "http.hpp"

#include <QUrl>

#include <curl/curl.h>

namespace http {

namespace {
size_t onBody(char *ptr, size_t size, size_t n, void *ud)
{
	static_cast<QByteArray *>(ud)->append(ptr, qsizetype(size * n));
	return size * n;
}
} // namespace

Response request(const char *method, const QString &url, const QStringList &headers, const QByteArray &body,
		 long timeoutSec)
{
	Response r;
	CURL *curl = curl_easy_init();
	if (!curl) {
		r.error = "curl init failed";
		return r;
	}
	struct curl_slist *hs = nullptr;
	for (const QString &h : headers)
		hs = curl_slist_append(hs, h.toUtf8().constData());
	const QByteArray u = url.toUtf8();
	curl_easy_setopt(curl, CURLOPT_URL, u.constData());
	curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, method);
	curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeoutSec);
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "obs-live-suite/1.0");
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, onBody);
	curl_easy_setopt(curl, CURLOPT_WRITEDATA, &r.body);
	if (!body.isEmpty() || strcmp(method, "POST") == 0 || strcmp(method, "PATCH") == 0 || strcmp(method, "PUT") == 0) {
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body.constData());
		curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, long(body.size()));
	}
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hs);
	const CURLcode rc = curl_easy_perform(curl);
	if (rc == CURLE_OK)
		curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &r.status);
	else
		r.error = curl_easy_strerror(rc);
	curl_slist_free_all(hs);
	curl_easy_cleanup(curl);
	return r;
}

QString formEncode(const QList<QPair<QString, QString>> &fields)
{
	QStringList parts;
	for (const auto &[k, v] : fields)
		parts << QString::fromLatin1(QUrl::toPercentEncoding(k)) + "=" + QString::fromLatin1(QUrl::toPercentEncoding(v));
	return parts.join('&');
}

} // namespace http
