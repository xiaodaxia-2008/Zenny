#include "http_client.h"
#include <cpr/cpr.h>

namespace zenny::core
{
namespace
{
void configureSession(cpr::Session &session, const HttpRequest &request)
{
    session.SetUrl(cpr::Url{request.url});
    cpr::Header headers;
    for (const auto &[key, value] : request.headers) {
        headers[key] = value;
    }
    session.SetHeader(headers);
    session.SetTimeout(cpr::Timeout{request.timeout});
    session.SetConnectTimeout(cpr::ConnectTimeout{request.timeout});
}
} // namespace

HttpResponse CprHttpClient::get(const HttpRequest &request)
{
    cpr::Session session;
    configureSession(session, request);
    const auto response = session.Get();
    return {response.status_code, response.text, response.error.message};
}

HttpResponse CprHttpClient::post(const HttpRequest &request)
{
    cpr::Session session;
    configureSession(session, request);
    session.SetBody(cpr::Body{request.body});
    const auto response = session.Post();
    return {response.status_code, response.text, response.error.message};
}
} // namespace zenny::core
