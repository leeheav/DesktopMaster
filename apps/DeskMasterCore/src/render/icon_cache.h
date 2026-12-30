#pragma once

#include <cstdint>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace deskmaster::render {

struct IconBitmap {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> bgraPremultiplied;  // width * height * 4 bytes
};

using IconReadyCallback = std::function<void(const std::string& itemId)>;

// Single low-priority background thread + strict bounded LRU cache (default 256 icons = ~2.3 MB max).
// Blocks on condition_variable when idle (0.00% CPU).
class AsyncIconCache {
public:
    AsyncIconCache(size_t maxEntries, IconReadyCallback onIconReady);
    ~AsyncIconCache();

    AsyncIconCache(const AsyncIconCache&) = delete;
    AsyncIconCache& operator=(const AsyncIconCache&) = delete;

    void Start();
    void Stop();
    void SetPaused(bool paused);
    [[nodiscard]] bool IsPaused() const noexcept;

    // Returns cached bitmap if present; otherwise enqueues async extraction and returns nullptr.
    [[nodiscard]] std::shared_ptr<const IconBitmap> GetOrRequest(
        const std::string& itemId,
        const std::wstring& canonicalPath,
        uint32_t iconPx,
        bool isCloudPlaceholder);

    void Clear();
    [[nodiscard]] size_t CachedCount() const;

private:
    struct Request {
        std::string itemId;
        std::wstring canonicalPath;
        uint32_t iconPx = 40;
        bool isCloudPlaceholder = false;
    };

    struct LruEntry {
        std::string key;
        std::shared_ptr<const IconBitmap> bitmap;
    };

    struct Impl;
    std::unique_ptr<Impl> m_impl;
};

}  // namespace deskmaster::render
