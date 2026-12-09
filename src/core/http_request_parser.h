#pragma once

#include <boost/beast/core/flat_buffer.hpp>
#include <boost/beast/http.hpp>
#include <expected>
#include <string>
#include <string_view>

namespace zenny::core
{
class HttpRequestParser
{
public:
    HttpRequestParser(std::size_t headerLimit, std::size_t bodyLimit);
    std::expected<void, std::string> append(std::string_view bytes);
    bool headersReady() const;
    bool complete() const;
    const boost::beast::http::request<boost::beast::http::string_body> &
    request() const;

private:
    boost::beast::flat_buffer m_buffer;
    boost::beast::http::request_parser<boost::beast::http::string_body>
        m_parser;
    bool m_headersChecked = false;
};
} // namespace zenny::core
