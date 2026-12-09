#pragma once

#include <chrono>
#include <map>
#include <string>

namespace zenny::core
{
struct HttpRequest
{
    std::string url;
    std::map<std::string, std::string> headers;
    std::string body;
    std::chrono::milliseconds timeout{30000};
};

struct HttpResponse
{
    long status = 0;
    std::string body;
    std::string error;
};

class HttpClient
{
public:
    virtual ~HttpClient() = default;
    virtual HttpResponse get(const HttpRequest &request) = 0;
    virtual HttpResponse post(const HttpRequest &request) = 0;
};

class CprHttpClient final : public HttpClient
{
public:
    HttpResponse get(const HttpRequest &request) override;
    HttpResponse post(const HttpRequest &request) override;
};
} // namespace zenny::core
