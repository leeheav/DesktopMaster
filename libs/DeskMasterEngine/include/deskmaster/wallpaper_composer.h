#pragma once

#include "deskmaster/database.h"

#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace deskmaster::wallpaper {

inline constexpr size_t kMaxWallpaperAreasPerMonitor = 16;

enum class FitMode : uint8_t {
    Fill = 0,     // Scale preserving aspect to cover area, crop overflow by anchor
    Fit = 1,      // Scale preserving aspect to fit entirely inside area
    Stretch = 2,  // Stretch to exact area bounds
    Tile = 3,     // Tile image across area
};

struct RectPx {
    int32_t x = 0;
    int32_t y = 0;
    int32_t w = 1920;
    int32_t h = 1080;
};

struct MonitorDescriptor {
    std::string monitorId;       // IDesktopWallpaper device path (empty for virtual fallback)
    std::string friendlyName;
    bool isPrimary = true;
    RectPx screenRect{};
    RectPx workAreaRect{};       // Excludes taskbar
    uint32_t dpi = 96;
};

struct WallpaperAreaSpec {
    std::string areaId;
    float x = 0.0f;              // Normalized [0, 1]
    float y = 0.0f;
    float w = 1.0f;
    float h = 1.0f;
    std::wstring imagePath;      // Local PNG / JPEG / BMP / WebP path
    FitMode fitMode = FitMode::Fill;
    float anchorX = 0.5f;        // [0, 1] crop anchor
    float anchorY = 0.5f;
    float zoom = 1.0f;           // >= 1.0
    uint32_t dimOverlayArgb = 0x00000000u;  // Optional per-area dimming overlay (0xAARRGGBB)
};

struct WallpaperCanvasSpec {
    std::string monitorId;
    int32_t widthPx = 1920;
    int32_t heightPx = 1080;
    RectPx workAreaLocalPx{0, 0, 1920, 1040};  // Local coordinates relative to monitor origin
    bool respectTaskbarWorkArea = true;
    uint32_t canvasBackgroundArgb = 0xFF121318u;
    float gutterPx = 10.0f;
    float areaCornerRadiusPx = 12.0f;
    std::vector<WallpaperAreaSpec> areas;  // Max 16 areas enforced
};

struct ComposeResult {
    bool ok = false;
    bool cacheHit = false;
    std::string cacheKey;
    std::filesystem::path outputPath;
    int64_t fileBytes = 0;
    double elapsedMs = 0.0;
    std::string errorMessage;
};

struct OriginalWallpaperSnapshot {
    std::string monitorId;
    std::wstring wallpaperPath;
    int32_t position = 4;  // DWPOS_FILL
};

// Built-in templates: "1-full", "2-split-h", "2-split-v", "3-asymmetric", "4-quad", "6-grid"
[[nodiscard]] std::vector<WallpaperAreaSpec> CreateWallpaperTemplateAreas(const std::string& templateId);

// Computes deterministic cache key from monitor geometry, styling parameters, and source image paths + mtimes.
[[nodiscard]] std::string ComputeCanvasCacheKey(const WallpaperCanvasSpec& spec);

// Offline WIC pull-based streaming downsample + Direct2D rounded-clip area composer.
// Immediately releases all offscreen WIC bitmaps & Direct2D render targets before returning (zero resident memory).
[[nodiscard]] ComposeResult ComposeStaticWallpaper(
    const WallpaperCanvasSpec& spec,
    const std::filesystem::path& outputFilePath);

// Cache-aware composition: returns cached file if unchanged; otherwise composes atomically & records in SQLite.
[[nodiscard]] ComposeResult ComposeOrGetCachedWallpaper(
    const WallpaperCanvasSpec& spec,
    const std::filesystem::path& cacheDir,
    const db::Database* db = nullptr);

// Multi-monitor enumeration and system wallpaper application via IDesktopWallpaper COM interface.
[[nodiscard]] std::vector<MonitorDescriptor> EnumerateMonitors();
[[nodiscard]] OriginalWallpaperSnapshot CaptureSystemWallpaper(const std::string& monitorId);
[[nodiscard]] bool ApplySystemWallpaper(
    const std::string& monitorId,
    const std::filesystem::path& imagePath,
    const db::Database* db = nullptr,
    const std::string& activeCacheKey = {});
[[nodiscard]] bool RestoreSystemWallpaper(const OriginalWallpaperSnapshot& snapshot);

// Helper to parse JSON canvas spec (used by both Core IPC and C ABI preview renderer for C# UI).
[[nodiscard]] bool ParseCanvasSpecFromJson(const std::string& jsonStr, WallpaperCanvasSpec& outSpec);

}  // namespace deskmaster::wallpaper
