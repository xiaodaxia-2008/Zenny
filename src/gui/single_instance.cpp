#include "single_instance.h"

#include "../core/app_data_dir.h"
#include "window_activation.h"

#include <boost/asio/buffer.hpp>
#include <boost/asio/error.hpp>
#include <boost/asio/local/stream_protocol.hpp>
#include <boost/asio/write.hpp>
#include <boost/system/error_code.hpp>

#include <cstdlib>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>

namespace zenny::gui
{
namespace
{
constexpr std::size_t kMaxMessage = 4096;
constexpr char kActivation = 'A';

// The socket path as the system's sockets take it: UTF-8 everywhere.
std::string socketPathString(const std::filesystem::path &path)
{
    const std::u8string utf8 = path.u8string();
    return std::string(reinterpret_cast<const char *>(utf8.data()),
                       utf8.size());
}

// One socket per user (the application data folder) and per desktop session
// (the display server's name, when there is one).
std::filesystem::path instanceSocketPath()
{
    std::string name{"zenny-gui"};
    for (const char *variable : {"WAYLAND_DISPLAY", "DISPLAY", "SESSIONNAME"}) {
        const char *value = std::getenv(variable);
        if (value && value[0]) {
            name += '-';
            name += value;
        }
    }
    for (char &character : name) {
        if (character == '/' || character == '\\' || character == ':') {
            character = '_';
        }
    }
    return zenny::core::appDataDir() / (name + ".sock");
}

// Asks the instance listening on the socket to come to the front: the
// activation token of the window system, when it gave one. False when nothing
// listens there.
bool sendActivation(const std::filesystem::path &path)
{
    boost::asio::io_context context;
    boost::asio::local::stream_protocol::socket socket(context);
    boost::system::error_code error;
    socket.connect(
        boost::asio::local::stream_protocol::endpoint(socketPathString(path)),
        error);
    if (error) {
        return false;
    }
    // The instance that stays may now come to the front.
    allowActivationForwarding();
    std::string message(1, kActivation);
    if (const char *token = std::getenv("XDG_ACTIVATION_TOKEN");
        token && token[0])
    {
        message += token;
    }
    boost::asio::write(socket, boost::asio::buffer(message), error);
    return !error;
}
} // namespace

struct SingleInstance::Impl
{
    explicit Impl(std::filesystem::path socketPath)
        : path(std::move(socketPath)), acceptor(context)
    {
    }

    std::filesystem::path path;
    boost::asio::io_context context;
    boost::asio::local::stream_protocol::acceptor acceptor;
};

SingleInstance::SingleInstance()
    : m_impl(std::make_unique<Impl>(instanceSocketPath()))
{
    std::error_code filesystemError;
    std::filesystem::create_directories(m_impl->path.parent_path(),
                                        filesystemError);

    // Another instance already listens: hand it the activation and leave.
    if (sendActivation(m_impl->path)) {
        m_state = State::Existing;
        return;
    }

    boost::system::error_code error;
    auto &acceptor = m_impl->acceptor;
    acceptor.open(boost::asio::local::stream_protocol(), error);
    if (!error) {
        acceptor.bind(boost::asio::local::stream_protocol::endpoint(
                          socketPathString(m_impl->path)),
                      error);
    }
    if (error == boost::asio::error::address_in_use) {
        // The file of an instance that died, or one that is starting: reach it
        // once more, then take its place.
        if (sendActivation(m_impl->path)) {
            m_state = State::Existing;
            return;
        }
        std::filesystem::remove(m_impl->path, filesystemError);
        error.clear();
        acceptor.bind(boost::asio::local::stream_protocol::endpoint(
                          socketPathString(m_impl->path)),
                      error);
    }
    if (!error) {
        acceptor.listen(boost::asio::socket_base::max_listen_connections,
                        error);
    }
    if (error) {
        return; // State::Error
    }
    // Only this user reaches the socket.
    std::filesystem::permissions(m_impl->path,
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace,
                                 filesystemError);
    acceptor.non_blocking(true, error);
    m_state = State::Primary;
}

SingleInstance::~SingleInstance()
{
    if (m_state == State::Primary && m_impl) {
        std::error_code ignored;
        std::filesystem::remove(m_impl->path, ignored);
    }
}

bool SingleInstance::takeActivation(std::string &token)
{
    if (m_state != State::Primary || !m_impl) {
        return false;
    }
    bool received = false;
    boost::system::error_code error;
    for (;;) {
        boost::asio::local::stream_protocol::socket socket(m_impl->context);
        m_impl->acceptor.accept(socket, error);
        if (error) {
            break;
        }
        socket.non_blocking(true, error);
        std::string message;
        char buffer[kMaxMessage];
        for (;;) {
            const std::size_t size =
                socket.read_some(boost::asio::buffer(buffer), error);
            if (error || size == 0) {
                break;
            }
            message.append(buffer, size);
        }
        if (!message.empty() && message[0] == kActivation) {
            token.assign(message, 1, std::string::npos);
            received = true;
        }
    }
    return received;
}
} // namespace zenny::gui
