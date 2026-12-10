#include "model_installer.h"
#include "archive.h"
#include "download.h"
#include <random>
#include <stdexcept>

namespace zenny::core
{
namespace
{
bool safeRelative(const std::filesystem::path &path)
{
    if (path.empty() || path.is_absolute() || path.has_root_name()) {
        return false;
    }
    for (const auto &part : path) {
        if (part == ".." || part == ".") {
            return false;
        }
    }
    return true;
}
} // namespace

ModelInstaller::~ModelInstaller()
{
    cancel();
    if (m_worker.joinable()) {
        m_worker.join();
    }
}

void ModelInstaller::cancel()
{
    std::lock_guard lock(m_control);
    if (m_worker.joinable()) {
        m_worker.request_stop();
    }
}

ModelInstallStatus ModelInstaller::status() const
{
    std::lock_guard lock(m_mutex);
    return m_status;
}

std::expected<void, std::string>
ModelInstaller::start(ModelInstallRequest request)
{
    std::lock_guard control(m_control);
    const auto name = std::filesystem::u8path(request.directory);
    if (request.id.empty() || !safeRelative(name) || name.has_parent_path() ||
        request.modelsRoot.empty() || request.requiredFiles.empty())
    {
        return std::unexpected("invalid model installation request");
    }
    for (const auto &file : request.requiredFiles) {
        if (!safeRelative(std::filesystem::u8path(file))) {
            return std::unexpected("invalid model file path");
        }
    }
    {
        std::lock_guard lock(m_mutex);
        if (m_status.running) {
            return std::unexpected("a model download is already running");
        }
        m_status = {true, request.id, 0, 0, "downloading", {}};
    }
    if (m_worker.joinable()) {
        m_worker.join();
    }
    try {
        m_worker = std::jthread([this, request = std::move(request),
                                 name](std::stop_token token) {
            std::filesystem::path staging;
            struct Cleanup
            {
                std::filesystem::path &path;
                ~Cleanup()
                {
                    if (!path.empty()) {
                        std::error_code error;
                        std::filesystem::remove_all(path, error);
                    }
                }
            } cleanup{staging};
            std::string failure;
            try {
                std::filesystem::create_directories(request.modelsRoot);
                const auto target = request.modelsRoot / name;
                if (std::filesystem::exists(target)) {
                    throw std::runtime_error("model directory already exists");
                }
                std::random_device random;
                for (int i = 0; i < 32; ++i) {
                    auto candidate =
                        request.modelsRoot /
                        (".zenny-install-" + std::to_string(random()) + "-" +
                         std::to_string(random()));
                    std::error_code error;
                    if (std::filesystem::create_directory(candidate, error)) {
                        staging = std::move(candidate);
                        break;
                    }
                }
                if (staging.empty()) {
                    throw std::runtime_error(
                        "cannot create temporary model directory");
                }
                DownloadOptions download{request.url,
                                         staging / "model.archive"};
                download.cancellation = token;
                download.progress = [this](std::uint64_t received,
                                           std::uint64_t total) {
                    std::lock_guard lock(m_mutex);
                    m_status.received = received;
                    m_status.total = total;
                };
                auto downloaded = downloadFile(download);
                if (!downloaded) {
                    throw std::runtime_error(downloaded.error());
                }
                {
                    std::lock_guard lock(m_mutex);
                    m_status.phase = "extracting";
                }
                auto extracted = extractArchive(
                    staging / "model.archive", staging / "extracted", [&] {
                        if (token.stop_requested()) {
                            throw std::runtime_error("installation cancelled");
                        }
                    });
                if (!extracted) {
                    throw std::runtime_error(extracted.error());
                }
                if (token.stop_requested()) {
                    throw std::runtime_error("installation cancelled");
                }
                const auto source = staging / "extracted" / name;
                for (const auto &file : request.requiredFiles) {
                    if (!std::filesystem::exists(source /
                                                 std::filesystem::u8path(file)))
                    {
                        throw std::runtime_error(
                            "downloaded model is missing required files");
                    }
                }
                if (std::filesystem::exists(target)) {
                    throw std::runtime_error("model directory already exists");
                }
                std::filesystem::rename(source, target);
            }
            catch (const std::exception &error) {
                failure = error.what();
            }
            if (!staging.empty()) {
                std::error_code error;
                std::filesystem::remove_all(staging, error);
                staging.clear();
            }
            std::lock_guard lock(m_mutex);
            m_status.running = false;
            m_status.phase = failure.empty() ? "complete" : "failed";
            m_status.error = std::move(failure);
        });
    }
    catch (const std::exception &error) {
        std::lock_guard lock(m_mutex);
        m_status.running = false;
        m_status.phase = "failed";
        m_status.error = error.what();
        return std::unexpected(error.what());
    }
    return {};
}
} // namespace zenny::core
