// Copyright (c) 2026 Westward Studio. All Rights Reserved.

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "extension_catalog.h"
#include "sha256.h"

namespace AE::Online {

struct ExtensionInstallOutcome final {
    bool installed = false;
    bool verified = false;
    std::string message;
    std::filesystem::path directory;
};

/// Verifies and installs one catalog extension into the engine Plugins root.
/// The archive must contain exactly one root-level .plugin descriptor
/// whose id/version/platform library agree with the trusted catalog listing.
[[nodiscard]] ExtensionInstallOutcome InstallExtensionPackage(
    const std::filesystem::path& archive,
    const ExtensionListing& listing,
    const ExtensionPackage& package,
    const std::filesystem::path& extensionsRoot);

/// Downloads, verifies and installs a catalog package off the editor thread.
class ExtensionDownload final {
public:
    enum class State : std::uint8_t { Running, Installed, Failed, Cancelled };
    ExtensionDownload(std::unique_ptr<IHttpClient> client, ExtensionListing listing,
                      ExtensionPackage package, std::filesystem::path extensionsRoot);
    ExtensionDownload(const ExtensionDownload&) = delete;
    ExtensionDownload& operator=(const ExtensionDownload&) = delete;
    ~ExtensionDownload();
    [[nodiscard]] State GetState() const noexcept { return m_state.load(); }
    [[nodiscard]] float Progress() const noexcept;
    [[nodiscard]] std::string Message() const;
    [[nodiscard]] const std::filesystem::path& InstalledDirectory() const noexcept { return m_installedDirectory; }
    void Cancel() noexcept { m_cancel.store(true); }
    void Wait();
private:
    void Run();
    void Finish(State state, std::string message);
    std::unique_ptr<IHttpClient> m_client;
    ExtensionListing m_listing;
    ExtensionPackage m_package;
    std::filesystem::path m_extensionsRoot;
    std::filesystem::path m_installedDirectory;
    std::atomic<State> m_state{State::Running};
    std::atomic<std::uint64_t> m_received{0U};
    std::atomic<std::uint64_t> m_total{0U};
    std::atomic<bool> m_cancel{false};
    std::atomic<bool> m_invalidSize{false};
    mutable std::mutex m_messageMutex;
    std::string m_message;
    std::thread m_worker;
};

} // namespace AE::Online
