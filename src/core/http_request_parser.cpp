#include "http_request_parser.h"
#include <boost/asio/buffer.hpp>

namespace zenny::core
{
namespace http = boost::beast::http;

HttpRequestParser::HttpRequestParser(std::size_t headerLimit,
                                     std::size_t bodyLimit)
{
    m_parser.header_limit(static_cast<std::uint32_t>(headerLimit));
    m_parser.body_limit(bodyLimit);
    m_parser.eager(true);
}

std::expected<void, std::string>
HttpRequestParser::append(std::string_view bytes)
{
    boost::asio::buffer_copy(m_buffer.prepare(bytes.size()),
                             boost::asio::buffer(bytes));
    m_buffer.commit(bytes.size());
    boost::beast::error_code error;
    auto consumed = m_parser.put(m_buffer.data(), error);
    m_buffer.consume(consumed);
    if (error && error != http::error::need_more) {
        return std::unexpected(error.message());
    }
    if (m_parser.is_header_done() && !m_headersChecked) {
        m_headersChecked = true;
        unsigned lengths = 0;
        unsigned encodings = 0;
        for (const auto &field : m_parser.get()) {
            lengths += field.name() == http::field::content_length;
            encodings += field.name() == http::field::transfer_encoding;
        }
        if (lengths > 1 || encodings > 1 || (lengths && encodings)) {
            return std::unexpected("invalid HTTP framing headers");
        }
    }
    return {};
}

bool HttpRequestParser::headersReady() const
{
    return m_parser.is_header_done();
}

bool HttpRequestParser::complete() const
{
    return m_parser.is_done();
}

const http::request<http::string_body> &HttpRequestParser::request() const
{
    return m_parser.get();
}
} // namespace zenny::core
