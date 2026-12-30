#include "icon_cache.h"

#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <atomic>
#include <condition_variable>
#include <deque>
#include <thread>
#include <unordered_set>

namespace deskmaster::render {

namespace {

std::shared_ptr<IconBitmap> ConvertHBitmapToPremultipliedBgra(HBITMAP hbm) {
    if (hbm == nullptr) {
        return nullptr;
    }
    BITMAP bm{};
    if (GetObjectW(hbm, sizeof(bm), &bm) == 0 || bm.bmWidth <= 0 || bm.bmHeight <= 0) {
        return nullptr;
    }

    const uint32_t w = static_cast<uint32_t>(bm.bmWidth);
    const uint32_t h = static_cast<uint32_t>(bm.bmHeight);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = static_cast<LONG>(w);
    bmi.bmiHeader.biHeight = -static_cast<LONG>(h);  // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    auto result = std::make_shared<IconBitmap>();
    result->width = w;
    result->height = h;
    result->bgraPremultiplied.resize(static_cast<size_t>(w) * h * 4u);

    wil::unique_hdc_window screenDc(GetDC(nullptr));
    if (!screenDc) {
        return nullptr;
    }
    if (GetDIBits(screenDc.get(), hbm, 0, h, result->bgraPremultiplied.data(), &bmi, DIB_RGB_COLORS) == 0) {
        return nullptr;
    }

    // Check if alpha channel is completely zero (legacy icon bitmap) -> treat as opaque
    bool anyAlpha = false;
    for (size_t i = 3; i < result->bgraPremultiplied.size(); i += 4) {
        if (result->bgraPremultiplied[i] != 0) {
            anyAlpha = true;
            break;
        }
    }
    if (!anyAlpha) {
        for (size_t i = 3; i < result->bgraPremultiplied.size(); i += 4) {
            result->bgraPremultiplied[i] = 255;
        }
    } else {
        // Premultiply RGB by alpha for Direct2D 32bppPBGRA
        for (size_t i = 0; i < result->bgraPremultiplied.size(); i += 4) {
            const uint32_t a = result->bgraPremultiplied[i + 3];
            result->bgraPremultiplied[i + 0] = static_cast<uint8_t>((result->bgraPremultiplied[i + 0] * a + 127u) / 255u);
            result->bgraPremultiplied[i + 1] = static_cast<uint8_t>((result->bgraPremultiplied[i + 1] * a + 127u) / 255u);
            result->bgraPremultiplied[i + 2] = static_cast<uint8_t>((result->bgraPremultiplied[i + 2] * a + 127u) / 255u);
        }
    }
    return result;
}

std::shared_ptr<IconBitmap> ExtractShellIcon(const std::wstring& path, uint32_t iconPx, bool isCloudPlaceholder) {
    // 1. Prefer IShellItemImageFactory (works for regular files, shortcuts, AND virtual items like ::{CLSID})
    wil::com_ptr<IShellItemImageFactory> factory;
    if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&factory))) && factory) {
        SIZE sz{static_cast<LONG>(iconPx), static_cast<LONG>(iconPx)};
        HBITMAP hbm = nullptr;
        // Always try cache-only first (especially mandatory for OneDrive cloud placeholders to avoid hydration!)
        HRESULT hr = factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_INCACHEONLY, &hbm);
        if (FAILED(hr) && !isCloudPlaceholder) {
            hr = factory->GetImage(sz, SIIGBF_ICONONLY, &hbm);
        }
        if (SUCCEEDED(hr) && hbm != nullptr) {
            wil::unique_hbitmap guard(hbm);
            auto bmp = ConvertHBitmapToPremultipliedBgra(hbm);
            if (bmp) {
                return bmp;
            }
        }
    }

    // 2. Fallback: SHGetFileInfoW with SHGFI_USEFILEATTRIBUTES for offline/cloud placeholders
    SHFILEINFOW sfi{};
    UINT flags = SHGFI_ICON | SHGFI_LARGEICON;
    if (isCloudPlaceholder) {
        flags |= SHGFI_USEFILEATTRIBUTES;
    }
    if (SHGetFileInfoW(path.c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi), flags) != 0 && sfi.hIcon != nullptr) {
        wil::unique_hicon iconGuard(sfi.hIcon);
        ICONINFO ii{};
        if (GetIconInfo(sfi.hIcon, &ii)) {
            wil::unique_hbitmap hbmColor(ii.hbmColor);
            wil::unique_hbitmap hbmMask(ii.hbmMask);
            if (hbmColor) {
                return ConvertHBitmapToPremultipliedBgra(hbmColor.get());
            }
        }
    }
    return nullptr;
}

}  // namespace

struct AsyncIconCache::Impl {
    size_t maxEntries = 256;
    IconReadyCallback onIconReady;

    mutable std::mutex mutex;
    std::condition_variable cv;
    std::list<LruEntry> lruList;
    std::unordered_map<std::string, std::list<LruEntry>::iterator> lruMap;
    std::deque<Request> pendingQueue;
    std::unordered_set<std::string> pendingKeys;
    std::atomic<bool> running{false};
    std::atomic<bool> paused{false};
    std::thread worker;

    void RunWorker() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        const bool comOwned = SUCCEEDED(comHr);
        auto uninit = wil::scope_exit([&] {
            if (comOwned) {
                CoUninitialize();
            }
        });

        while (running.load()) {
            Request req{};
            {
                std::unique_lock<std::mutex> lock(mutex);
                cv.wait(lock, [&] { return !running.load() || (!paused.load() && !pendingQueue.empty()); });
                if (!running.load()) {
                    break;
                }
                req = std::move(pendingQueue.front());
                pendingQueue.pop_front();
                pendingKeys.erase(req.itemId);
            }

            auto bmp = ExtractShellIcon(req.canonicalPath, req.iconPx, req.isCloudPlaceholder);
            if (!bmp) {
                continue;
            }

            {
                std::lock_guard<std::mutex> lock(mutex);
                auto existing = lruMap.find(req.itemId);
                if (existing != lruMap.end()) {
                    existing->second->bitmap = bmp;
                    lruList.splice(lruList.begin(), lruList, existing->second);
                } else {
                    while (lruList.size() >= maxEntries && !lruList.empty()) {
                        lruMap.erase(lruList.back().key);
                        lruList.pop_back();
                    }
                    lruList.push_front(LruEntry{req.itemId, bmp});
                    lruMap[req.itemId] = lruList.begin();
                }
            }

            if (onIconReady) {
                onIconReady(req.itemId);
            }
        }
    }
};

AsyncIconCache::AsyncIconCache(size_t maxEntries, IconReadyCallback onIconReady)
    : m_impl(std::make_unique<Impl>()) {
    m_impl->maxEntries = (maxEntries == 0) ? 256u : maxEntries;
    m_impl->onIconReady = std::move(onIconReady);
}

AsyncIconCache::~AsyncIconCache() {
    Stop();
}

void AsyncIconCache::Start() {
    if (m_impl->running.exchange(true)) {
        return;
    }
    m_impl->worker = std::thread([this] { m_impl->RunWorker(); });
}

void AsyncIconCache::Stop() {
    if (!m_impl || !m_impl->running.exchange(false)) {
        return;
    }
    m_impl->cv.notify_all();
    if (m_impl->worker.joinable()) {
        m_impl->worker.join();
    }
}

void AsyncIconCache::SetPaused(bool paused) {
    if (!m_impl) {
        return;
    }
    m_impl->paused.store(paused);
    if (!paused) {
        m_impl->cv.notify_all();
    }
}

bool AsyncIconCache::IsPaused() const noexcept {
    return m_impl ? m_impl->paused.load() : false;
}

std::shared_ptr<const IconBitmap> AsyncIconCache::GetOrRequest(
    const std::string& itemId,
    const std::wstring& canonicalPath,
    uint32_t iconPx,
    bool isCloudPlaceholder) {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    auto it = m_impl->lruMap.find(itemId);
    if (it != m_impl->lruMap.end()) {
        m_impl->lruList.splice(m_impl->lruList.begin(), m_impl->lruList, it->second);
        return it->second->bitmap;
    }
    if (m_impl->running.load() && m_impl->pendingKeys.insert(itemId).second) {
        m_impl->pendingQueue.push_back(Request{itemId, canonicalPath, iconPx, isCloudPlaceholder});
        m_impl->cv.notify_one();
    }
    return nullptr;
}

void AsyncIconCache::Clear() {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    m_impl->lruList.clear();
    m_impl->lruMap.clear();
    m_impl->pendingQueue.clear();
    m_impl->pendingKeys.clear();
}

size_t AsyncIconCache::CachedCount() const {
    std::lock_guard<std::mutex> lock(m_impl->mutex);
    return m_impl->lruMap.size();
}

}  // namespace deskmaster::render
