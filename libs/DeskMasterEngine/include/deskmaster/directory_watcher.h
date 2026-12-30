#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace deskmaster::shell {

struct DirectoryChangeBatch {
    std::string watchTag;
    std::filesystem::path directory;
    std::vector<std::wstring> changedRelativePaths;
    bool overflowRescanRequired = false;
};

using DirectoryChangeCallback = std::function<void(const DirectoryChangeBatch& batch)>;

// Pure IOCP-based Overlapped ReadDirectoryChangesW watcher with 200ms sliding debounce (800ms max cap).
// Consumes 0.00% idle CPU while blocked on GetQueuedCompletionStatus.
class DirectoryWatcher {
public:
    DirectoryWatcher(
        DirectoryChangeCallback callback,
        uint32_t debounceMs = 200,
        uint32_t maxCoalesceMs = 800);
    ~DirectoryWatcher();

    DirectoryWatcher(const DirectoryWatcher&) = delete;
    DirectoryWatcher& operator=(const DirectoryWatcher&) = delete;

    [[nodiscard]] bool AddWatch(const std::string& tag, const std::filesystem::path& directory);
    void RemoveWatch(const std::string& tag);

    [[nodiscard]] bool Start();
    void Stop();

private:
    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace deskmaster::shell
