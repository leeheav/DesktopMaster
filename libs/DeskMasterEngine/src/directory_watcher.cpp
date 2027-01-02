#include "deskmaster/directory_watcher.h"

#include <windows.h>
#include <wil/resource.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace deskmaster::shell {

namespace {

constexpr ULONG_PTR kWakeKeyStop = 1;
constexpr ULONG_PTR kWatchKeyBase = 100;
constexpr DWORD kWatchBufferSize = 32768;

constexpr DWORD kNotifyFilter =
    FILE_NOTIFY_CHANGE_FILE_NAME |
    FILE_NOTIFY_CHANGE_DIR_NAME |
    FILE_NOTIFY_CHANGE_SIZE |
    FILE_NOTIFY_CHANGE_LAST_WRITE |
    FILE_NOTIFY_CHANGE_ATTRIBUTES;

}  // namespace

struct DirectoryWatcher::Impl {
    struct WatchEntry {
        ULONG_PTR key = 0;
        std::string tag;
        std::filesystem::path directory;
        wil::unique_hfile dirHandle;
        OVERLAPPED overlapped{};
        std::vector<uint8_t> buffer;
        bool inFlight = false;
        bool removed = false;

        // Pending debounced batch state
        bool hasPending = false;
        bool overflowed = false;
        std::unordered_set<std::wstring> changedPaths;
        std::chrono::steady_clock::time_point firstEventAt{};
        std::chrono::steady_clock::time_point lastEventAt{};
    };

    DirectoryChangeCallback callback;
    uint32_t debounceMs = 200;
    uint32_t maxCoalesceMs = 800;

    wil::unique_handle iocp;
    std::mutex mutex;
    std::vector<std::unique_ptr<WatchEntry>> watches;
    ULONG_PTR nextKey = kWatchKeyBase;
    std::atomic<bool> running{false};
    std::thread worker;

    bool ArmWatch(WatchEntry& entry) {
        if (!entry.dirHandle || entry.removed || entry.inFlight) {
            return false;
        }
        entry.overlapped = {};
        const BOOL ok = ReadDirectoryChangesW(
            entry.dirHandle.get(),
            entry.buffer.data(),
            static_cast<DWORD>(entry.buffer.size()),
            FALSE,
            kNotifyFilter,
            nullptr,
            &entry.overlapped,
            nullptr);
        entry.inFlight = ok != FALSE;
        return entry.inFlight;
    }

    bool Attach(WatchEntry& entry) {
        return CreateIoCompletionPort(entry.dirHandle.get(), iocp.get(), entry.key, 0) &&
               ArmWatch(entry);
    }

    // CancelIoEx is asynchronous. The IOCP worker owns the storage until it
    // dequeues the final completion (success or cancellation) for this key.
    void Retire(WatchEntry& entry) {
        entry.removed = true;
        entry.hasPending = false;
        if (entry.inFlight) {
            CancelIoEx(entry.dirHandle.get(), &entry.overlapped);
        }
    }

    void ParseNotifications(WatchEntry& entry, DWORD bytesTransferred) {
        const auto now = std::chrono::steady_clock::now();
        if (!entry.hasPending) {
            entry.hasPending = true;
            entry.firstEventAt = now;
        }
        entry.lastEventAt = now;

        if (bytesTransferred == 0) {
            entry.overflowed = true;
            return;
        }

        const uint8_t* ptr = entry.buffer.data();
        while (true) {
            const auto* info = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(ptr);
            const size_t charCount = info->FileNameLength / sizeof(wchar_t);
            if (charCount > 0) {
                entry.changedPaths.emplace(info->FileName, charCount);
            }
            if (info->NextEntryOffset == 0) {
                break;
            }
            ptr += info->NextEntryOffset;
            if (ptr >= entry.buffer.data() + bytesTransferred) {
                break;
            }
        }
    }

    DWORD ComputeNextTimeoutMs() {
        const auto now = std::chrono::steady_clock::now();
        DWORD minWait = INFINITE;
        std::lock_guard<std::mutex> lock(mutex);
        for (const auto& w : watches) {
            if (!w->hasPending) {
                continue;
            }
            const auto sinceLast = std::chrono::duration_cast<std::chrono::milliseconds>(now - w->lastEventAt).count();
            const auto sinceFirst = std::chrono::duration_cast<std::chrono::milliseconds>(now - w->firstEventAt).count();
            const int64_t remDebounce = static_cast<int64_t>(debounceMs) - sinceLast;
            const int64_t remMax = static_cast<int64_t>(maxCoalesceMs) - sinceFirst;
            const int64_t rem = (remDebounce < remMax) ? remDebounce : remMax;
            if (rem <= 0) {
                return 0;
            }
            if (minWait == INFINITE || static_cast<DWORD>(rem) < minWait) {
                minWait = static_cast<DWORD>(rem);
            }
        }
        return minWait;
    }

    void FlushDueBatches() {
        const auto now = std::chrono::steady_clock::now();
        std::vector<DirectoryChangeBatch> ready;

        {
            std::lock_guard<std::mutex> lock(mutex);
            for (auto& w : watches) {
                if (!w->hasPending) {
                    continue;
                }
                const auto sinceLast = std::chrono::duration_cast<std::chrono::milliseconds>(now - w->lastEventAt).count();
                const auto sinceFirst = std::chrono::duration_cast<std::chrono::milliseconds>(now - w->firstEventAt).count();
                if (sinceLast >= static_cast<int64_t>(debounceMs) || sinceFirst >= static_cast<int64_t>(maxCoalesceMs)) {
                    DirectoryChangeBatch batch{};
                    batch.watchTag = w->tag;
                    batch.directory = w->directory;
                    batch.overflowRescanRequired = w->overflowed;
                    batch.changedRelativePaths.assign(w->changedPaths.begin(), w->changedPaths.end());

                    w->hasPending = false;
                    w->overflowed = false;
                    w->changedPaths.clear();
                    ready.push_back(std::move(batch));
                }
            }
        }

        if (callback) {
            for (const auto& b : ready) {
                callback(b);
            }
        }
    }

    void RunLoop() {
        for (;;) {
            const DWORD timeoutMs = ComputeNextTimeoutMs();
            DWORD bytes = 0;
            ULONG_PTR key = 0;
            LPOVERLAPPED ov = nullptr;
            const BOOL ok = GetQueuedCompletionStatus(iocp.get(), &bytes, &key, &ov, timeoutMs);
            const DWORD error = ok ? ERROR_SUCCESS : GetLastError();
            if (ov != nullptr) {
                std::lock_guard<std::mutex> lock(mutex);
                for (auto it = watches.begin(); it != watches.end(); ++it) {
                    auto& entry = **it;
                    if (entry.key != key) {
                        continue;
                    }
                    entry.inFlight = false;
                    if (entry.removed) {
                        watches.erase(it);
                    } else {
                        ParseNotifications(entry, ok ? bytes : 0);
                        // Retry notification overflow, but avoid an immediate error
                        // loop on a deleted directory or a disconnected volume.
                        if ((!ok && error != ERROR_NOTIFY_ENUM_DIR) || !ArmWatch(entry)) {
                            entry.overflowed = true;
                        }
                    }
                    break;
                }
            }
            if (!running.load()) {
                std::lock_guard<std::mutex> lock(mutex);
                if (watches.empty()) {
                    return;
                }
            } else {
                FlushDueBatches();
            }
        }
    }
};

DirectoryWatcher::DirectoryWatcher(
    DirectoryChangeCallback callback,
    uint32_t debounceMs,
    uint32_t maxCoalesceMs)
    : m_impl(std::make_unique<Impl>()) {
    m_impl->callback = std::move(callback);
    m_impl->debounceMs = debounceMs;
    m_impl->maxCoalesceMs = maxCoalesceMs;
}

DirectoryWatcher::~DirectoryWatcher() {
    Stop();
}

bool DirectoryWatcher::AddWatch(const std::string& tag, const std::filesystem::path& directory) {
    std::error_code ec;
    if (tag.empty() || directory.empty() || !std::filesystem::is_directory(directory, ec)) {
        return false;
    }

    wil::unique_hfile hDir(CreateFileW(
        directory.c_str(),
        FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
        nullptr));
    if (!hDir) {
        return false;
    }

    auto entry = std::make_unique<Impl::WatchEntry>();
    entry->tag = tag;
    entry->directory = directory;
    entry->dirHandle = std::move(hDir);
    entry->buffer.resize(kWatchBufferSize);

    std::lock_guard<std::mutex> lock(m_impl->mutex);
    if (!m_impl->running && m_impl->iocp) {
        return false;  // Stop is draining outstanding requests.
    }
    for (const auto& watch : m_impl->watches) {
        if (!watch->removed && watch->tag == tag) {
            return false;
        }
    }
    entry->key = m_impl->nextKey++;
    m_impl->watches.push_back(std::move(entry));
    if (m_impl->running && !m_impl->Attach(*m_impl->watches.back())) {
        m_impl->watches.pop_back();
        return false;
    }
    return true;
}

void DirectoryWatcher::RemoveWatch(const std::string& tag) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    for (auto it = m_impl->watches.begin(); it != m_impl->watches.end(); ++it) {
        if (!(*it)->removed && (*it)->tag == tag) {
            m_impl->Retire(**it);
            if (!(*it)->inFlight) {
                m_impl->watches.erase(it);
            }
            return;
        }
    }
}

bool DirectoryWatcher::Start() {
    std::unique_lock lock(m_impl->mutex);
    if (m_impl->iocp) {
        return m_impl->running.load();
    }
    m_impl->iocp.reset(CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1));
    if (!m_impl->iocp) {
        return false;
    }
    m_impl->running.store(true);
    m_impl->worker = std::thread([this] { m_impl->RunLoop(); });
    // Arm synchronously so changes immediately after Start cannot be missed.
    for (auto& watch : m_impl->watches) {
        if (!m_impl->Attach(*watch)) {
            lock.unlock();
            Stop();
            return false;
        }
    }
    return true;
}

void DirectoryWatcher::Stop() {
    {
        std::lock_guard<std::mutex> lock(m_impl->mutex);
        if (!m_impl->running.exchange(false)) {
            return;
        }
        for (auto& watch : m_impl->watches) {
            m_impl->Retire(*watch);
        }
        std::erase_if(m_impl->watches, [](const auto& w) { return !w->inFlight; });
        PostQueuedCompletionStatus(m_impl->iocp.get(), 0, kWakeKeyStop, nullptr);
    }
    if (m_impl->worker.joinable()) {
        m_impl->worker.join();
    }
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->iocp.reset();
}

}  // namespace deskmaster::shell
