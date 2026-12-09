#include "edge_tts.h"
#include "audio_decode.h"
#include "edge_gec.h"
#include "tls_roots.h"
#include <algorithm>
#include <boost/asio.hpp>
#include <boost/asio/ssl.hpp>
#include <boost/beast.hpp>
#include <boost/beast/ssl.hpp>
#include <boost/beast/websocket/ssl.hpp>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <curl/curl.h>
#include <iomanip>
#include <openssl/rand.h>
#include <openssl/sha.h>
#include <sstream>
#include <stdexcept>

namespace zenny::core
{
namespace beast = boost::beast;
namespace net = boost::asio;
namespace ssl = net::ssl;
namespace websocket = beast::websocket;
using tcp = net::ip::tcp;

namespace
{
constexpr auto token = "6A5AA1D4EAFF4E9FB37E23D68491D6F4";

std::string hex(const unsigned char *bytes, std::size_t size)
{
    std::ostringstream out;
    out << std::uppercase << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < size; ++i) {
        out << std::setw(2) << static_cast<int>(bytes[i]);
    }
    return out.str();
}

std::string nonce()
{
    unsigned char bytes[16];
    if (RAND_bytes(bytes, sizeof(bytes)) != 1) {
        throw std::runtime_error("secure random generation failed");
    }
    return hex(bytes, sizeof(bytes));
}

std::string gec(std::int64_t seconds)
{
    return edgeSecMsGec(seconds);
}

std::string escape(const std::string &text)
{
    std::string out;
    for (unsigned char ch : text) {
        switch (ch) {
        case '&':
            out += "&amp;";
            break;
        case '<':
            out += "&lt;";
            break;
        case '>':
            out += "&gt;";
            break;
        case '"':
            out += "&quot;";
            break;
        case '\'':
            out += "&apos;";
            break;
        default:
            out += (ch < 32 && ch != 9 && ch != 10 && ch != 13)
                       ? ' '
                       : static_cast<char>(ch);
        }
    }
    return out;
}
} // namespace

static std::vector<std::uint8_t>
synthesizeAt(const std::string &text, const std::string &voice, double speed,
             std::int64_t timestamp, bool retry)
{
    if (text.empty() || text.size() > 4000 || voice.empty() ||
        voice.size() > 128 || !std::isfinite(speed) || speed < 0.25 ||
        speed > 4.0)
    {
        throw std::invalid_argument("Edge TTS requires text of 1..4000 UTF-8 "
                                    "bytes, a voice, and speed 0.25..4");
    }
    constexpr auto host = "speech.platform.bing.com";
    net::io_context io;
    ssl::context tls(ssl::context::tls_client);
    loadSystemTlsRoots(tls);
    tls.set_verify_mode(ssl::verify_peer);
    tcp::resolver resolver(io);
    websocket::stream<beast::ssl_stream<beast::tcp_stream>> ws(io, tls);
    if (!SSL_set_tlsext_host_name(ws.next_layer().native_handle(), host)) {
        throw std::runtime_error("TLS SNI failed");
    }
    ws.next_layer().set_verify_callback(ssl::host_name_verification(host));
    beast::get_lowest_layer(ws).expires_after(std::chrono::seconds(30));
    const char *proxyEnv = std::getenv("HTTPS_PROXY");
    if (!proxyEnv || !*proxyEnv) {
        proxyEnv = std::getenv("https_proxy");
    }
    if (proxyEnv && *proxyEnv) {
        std::string proxy(proxyEnv);
        if (proxy.starts_with("http://")) {
            proxy.erase(0, 7);
        }
        else {
            throw std::runtime_error(
                "Edge TTS supports HTTP CONNECT proxies only");
        }
        if (proxy.find('@') != std::string::npos) {
            throw std::runtime_error(
                "authenticated Edge TTS proxies are not supported");
        }
        const auto colon = proxy.rfind(':');
        const auto proxyHost = proxy.substr(0, colon);
        const auto proxyPort = colon == std::string::npos
                                   ? std::string("80")
                                   : proxy.substr(colon + 1);
        beast::get_lowest_layer(ws).connect(
            resolver.resolve(proxyHost, proxyPort));
        beast::http::request<beast::http::empty_body> connect{
            beast::http::verb::connect, std::string(host) + ":443", 11};
        connect.set(beast::http::field::host, std::string(host) + ":443");
        beast::http::write(beast::get_lowest_layer(ws), connect);
        beast::flat_buffer proxyBuffer;
        beast::http::response_parser<beast::http::empty_body> parser;
        parser.skip(true);
        beast::http::read(beast::get_lowest_layer(ws), proxyBuffer, parser);
        if (parser.get().result() != beast::http::status::ok) {
            throw std::runtime_error("Edge TTS proxy CONNECT failed: HTTP " +
                                     std::to_string(parser.get().result_int()));
        }
    }
    else {
        beast::get_lowest_layer(ws).connect(resolver.resolve(host, "443"));
    }
    ws.next_layer().handshake(ssl::stream_base::client);
    ws.set_option(
        websocket::stream_base::timeout::suggested(beast::role_type::client));
    ws.set_option(
        websocket::stream_base::decorator([](websocket::request_type &r) {
            r.set(beast::http::field::user_agent,
                  "Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/143.0.0.0 "
                  "Safari/537.36 Edg/143.0.0.0");
            r.set(beast::http::field::origin,
                  "chrome-extension://jdiccldimpdaibmpdkjnbmckianbfold");
            r.set(beast::http::field::cookie, "muid=" + nonce() + ";");
            r.set(beast::http::field::accept_language, "en-US,en;q=0.9");
            r.set(beast::http::field::pragma, "no-cache");
            r.set(beast::http::field::cache_control, "no-cache");
        }));
    const std::string target =
        std::string("/consumer/speech/synthesize/readaloud/edge/"
                    "v1?TrustedClientToken=") +
        token + "&ConnectionId=" + nonce() + "&Sec-MS-GEC=" + gec(timestamp) +
        "&Sec-MS-GEC-Version=2-143.0.3650.75";
    websocket::response_type handshakeResponse;
    beast::error_code handshakeError;
    ws.handshake(handshakeResponse, host, target, handshakeError);
    if (handshakeError && retry && handshakeResponse.result_int() == 403) {
        const auto date =
            std::string(handshakeResponse[beast::http::field::date]);
        const auto serverTime = curl_getdate(date.c_str(), nullptr);
        if (serverTime >= 0) {
            return synthesizeAt(text, voice, speed, serverTime, false);
        }
    }
    if (handshakeError) {
        throw std::runtime_error(
            "Edge TTS websocket handshake failed: HTTP " +
            std::to_string(handshakeResponse.result_int()) + " " +
            handshakeError.message());
    }
    ws.text(true);
    const std::string config =
        "Content-Type:application/json; "
        "charset=utf-8\r\nPath:speech.config\r\n\r\n{\"context\":{"
        "\"synthesis\":{\"audio\":{\"metadataoptions\":{"
        "\"sentenceBoundaryEnabled\":\"false\",\"wordBoundaryEnabled\":"
        "\"false\"},\"outputFormat\":\"audio-24khz-48kbitrate-mono-mp3\"}}}}";
    ws.write(net::buffer(config));
    const int rate =
        std::clamp(static_cast<int>((speed - 1.0) * 100), -50, 300);
    const std::string ssml =
        "<speak version='1.0' xmlns='http://www.w3.org/2001/10/synthesis' "
        "xml:lang='en-US'><voice name='" +
        escape(voice) + "'><prosody pitch='+0Hz' rate='" +
        (rate >= 0 ? "+" : "") + std::to_string(rate) + "%' volume='+0%'>" +
        escape(text) + "</prosody></voice></speak>";
    const std::string message =
        "X-RequestId:" + nonce() +
        "\r\nContent-Type:application/ssml+xml\r\nPath:ssml\r\n\r\n" + ssml;
    ws.write(net::buffer(message));
    std::vector<std::uint8_t> audio;
    for (;;) {
        beast::flat_buffer buffer;
        ws.read(buffer);
        const auto bytes = beast::buffers_to_string(buffer.data());
        if (ws.got_text()) {
            if (bytes.find("Path:turn.end") != std::string::npos) {
                break;
            }
        }
        else if (bytes.size() >= 2) {
            const auto header = (static_cast<unsigned char>(bytes[0]) << 8) |
                                static_cast<unsigned char>(bytes[1]);
            if (header + 2 <= bytes.size() &&
                bytes.substr(2, header).find("Path:audio") != std::string::npos)
            {
                audio.insert(audio.end(), bytes.begin() + 2 + header,
                             bytes.end());
            }
            if (audio.size() > 16 * 1024 * 1024) {
                throw std::runtime_error("Edge TTS audio exceeds limit");
            }
        }
    }
    if (audio.empty()) {
        throw std::runtime_error("Edge TTS returned no audio");
    }
    return audio;
}

std::vector<std::vector<std::uint8_t>>
edgeSynthesizeChunks(const std::string &text, const std::string &voice,
                     double speed)
{
    if (text.empty() || text.size() > 100000) {
        throw std::invalid_argument(
            "Edge TTS text must contain 1..100000 UTF-8 bytes");
    }
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
    std::vector<std::vector<std::uint8_t>> result;
    std::size_t pos = 0;
    while (pos < text.size()) {
        std::size_t end = std::min(pos + 3000, text.size());
        if (end < text.size()) {
            while (end > pos &&
                   (static_cast<unsigned char>(text[end]) & 0xC0) == 0x80)
            {
                --end;
            }
        }
        if (end == pos) {
            throw std::invalid_argument("invalid UTF-8 text");
        }
        result.push_back(
            synthesizeAt(text.substr(pos, end - pos), voice, speed, now, true));
        pos = end;
    }
    return result;
}

std::vector<std::uint8_t> edgeSynthesize(const std::string &text,
                                         const std::string &voice, double speed)
{
    std::vector<std::uint8_t> result;
    for (const auto &chunk : edgeSynthesizeChunks(text, voice, speed)) {
        result.insert(result.end(), chunk.begin(), chunk.end());
    }
    return result;
}

std::expected<std::vector<std::uint8_t>, std::string>
decodeEdgeAudio(std::span<const std::vector<std::uint8_t>> chunks)
{
    constexpr std::size_t maxFrames = 24000ULL * 600;
    std::vector<std::uint8_t> pcm;
    if (chunks.empty()) {
        return std::unexpected("Edge TTS returned no audio");
    }
    for (const auto &chunk : chunks) {
        const auto decoded = decodeNativeAudio(chunk, {maxFrames, 24000, 1});
        if (!decoded) {
            return std::unexpected("Edge TTS audio decode failed: " +
                                   decoded.error().message());
        }
        if (decoded->samples.size() > maxFrames - pcm.size() / 2) {
            return std::unexpected("Edge TTS audio exceeds 10 minutes");
        }
        const auto bytes = pcm16LittleEndian(decoded->samples);
        pcm.insert(pcm.end(), bytes.begin(), bytes.end());
    }
    return pcm;
}

std::vector<std::uint8_t> edgeSynthesizePcm(const std::string &text,
                                            const std::string &voice,
                                            double speed)
{
    auto decoded = decodeEdgeAudio(edgeSynthesizeChunks(text, voice, speed));
    if (!decoded) {
        throw std::runtime_error(decoded.error());
    }
    return std::move(*decoded);
}
} // namespace zenny::core
