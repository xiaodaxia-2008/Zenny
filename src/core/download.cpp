#include "download.h"
#include "file_replace.h"

#include <cpr/cpr.h>
#include <fstream>
#include <random>

namespace zenny::core
{
std::expected<void, std::string> downloadFile(const DownloadOptions &options)
{
    if ((!options.url.starts_with("https://") &&
         !options.url.starts_with("http://")) ||
        options.destination.empty() || options.timeout.count() <= 0)
    {
        return std::unexpected("Invalid download options");
    }
    if (options.cancellation.stop_requested()) {
        return std::unexpected("Download cancelled");
    }
    auto parent = options.destination.parent_path();
    if (parent.empty()) {
        parent = ".";
    }
    std::filesystem::path temporaryDirectory;
    std::random_device random;
    for (int attempt = 0; attempt < 32; ++attempt) {
        auto candidate =
            parent / (".zenny-download-" + std::to_string(random()) + "-" +
                      std::to_string(random()));
        std::error_code ec;
        if (std::filesystem::create_directory(candidate, ec)) {
            temporaryDirectory = std::move(candidate);
            break;
        }
    }
    if (temporaryDirectory.empty()) {
        return std::unexpected("Cannot create temporary download directory");
    }

    struct Cleanup
    {
        std::filesystem::path path;

        ~Cleanup()
        {
            std::error_code ec;
            std::filesystem::remove_all(path, ec);
        }
    } cleanup{temporaryDirectory};

    const auto temporaryFile = temporaryDirectory / "download";
    std::ofstream output(temporaryFile, std::ios::binary | std::ios::trunc);
    if (!output) {
        return std::unexpected("Cannot create download file");
    }
    cpr::Session session;
    session.SetUrl(cpr::Url{options.url});
    session.SetTimeout(cpr::Timeout{options.timeout});
    session.SetConnectTimeout(cpr::ConnectTimeout{std::chrono::seconds(30)});
    session.SetRedirect(cpr::Redirect{true});
    curl_easy_setopt(
        session.GetCurlHolder()->handle, CURLOPT_REDIR_PROTOCOLS_STR,
        options.url.starts_with("https://") ? "https" : "http,https");
    if (options.progress || options.cancellation.stop_possible()) {
        session.SetProgressCallback(cpr::ProgressCallback{
            [&](cpr::cpr_pf_arg_t total, cpr::cpr_pf_arg_t now,
                cpr::cpr_pf_arg_t, cpr::cpr_pf_arg_t, intptr_t) {
                if (options.progress && total > 0 && now >= 0) {
                    options.progress(static_cast<std::uint64_t>(now),
                                     static_cast<std::uint64_t>(total));
                }
                return !options.cancellation.stop_requested();
            }});
    }
    const auto response = session.Download(output);
    output.close();
    if (options.cancellation.stop_requested()) {
        return std::unexpected("Download cancelled");
    }
    if (response.error || response.status_code < 200 ||
        response.status_code >= 300 || !output)
    {
        if (response.error) {
            return std::unexpected(response.error.message);
        }
        if (response.status_code < 200 || response.status_code >= 300) {
            return std::unexpected("HTTP status " +
                                   std::to_string(response.status_code));
        }
        return std::unexpected("Cannot finish writing download file");
    }
    std::string error;
    if (!replaceFile(temporaryFile, options.destination, error)) {
        return std::unexpected("Cannot replace download file: " + error);
    }
    return {};
}
} // namespace zenny::core
