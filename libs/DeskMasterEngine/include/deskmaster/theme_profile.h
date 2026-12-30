#pragma once

#include "deskmaster/wallpaper_composer.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace deskmaster::theme {

enum class ColorMode : uint8_t {
    Dark = 0,
    Light = 1,
    FollowSystem = 2,
};

enum class ThemeVisualStyle : uint8_t {
    IosLiquidGlass = 0,  // Default: luminous iOS 26 Liquid Glass with specular rim & refraction sheen
    MinimalClean = 1,    // Airy Swiss/Apple minimalist light frosted card
    EuropeanClassic = 2, // Deep velvet-navy & champagne gold double-frame with corner ornaments
    CartoonPop = 3,      // Playful pastel bubble card with bold outline & coral header pill
    CyberNeon = 4,       // Dark obsidian glass with cyan-to-violet glowing gradient rim
    NordicSage = 5,      // Soft botanical sage-linen frosted glass, gentle on the eyes
};

struct ThemeConfig {
    std::string id = "theme-ios-liquid-glass";
    std::string name = "iOS 液态玻璃";
    std::string description = "通透流体磨砂 · 顶部镜面高光 · 胶囊徽章";
    ColorMode colorMode = ColorMode::Dark;
    ThemeVisualStyle visualStyle = ThemeVisualStyle::IosLiquidGlass;

    uint32_t groupBackgroundArgb = 0x52162234u;
    uint32_t titleBarBackgroundArgb = 0x26FFFFFFu;
    uint32_t groupBorderArgb = 0x8CFFFFFFu;
    uint32_t accentArgb = 0xFF60B8FFu;
    uint32_t textArgb = 0xFAFFFFFFu;
    uint32_t subTextArgb = 0xD8DCE8F8u;
    float groupCornerRadiusDip = 22.0f;
    float borderThicknessDip = 1.25f;
    std::wstring fontFamily = L"Microsoft YaHei UI";
    float titleFontSizeDip = 13.5f;
    float itemFontSizeDip = 11.5f;
    float iconSizeDip = 40.0f;

    // FR-094: Zero-idle-GPU precomputed static Gaussian blur frosted glass
    bool staticBlurEnabled = true;
    int32_t staticBlurRadiusPx = 18;
    float staticBlurTintOpacity = 0.28f;
};

struct StaticBackdropTile {
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> bgraPremultiplied;
};

struct SceneProfile {
    std::string id;
    std::string name;
    std::string hotkeyLabel;
    uint32_t hotkeyVk = 0;
    std::string themeId;
    bool hideAllFences = false;
    std::unordered_set<std::string> hiddenGroupIds;
    std::optional<wallpaper::WallpaperCanvasSpec> wallpaperSpec;
};

[[nodiscard]] bool IsSystemLightThemeEnabled() noexcept;
[[nodiscard]] ThemeConfig ResolveEffectiveTheme(const ThemeConfig& raw);

// Returns 6 handcrafted presets: iOS 液态玻璃, 极简浅白, 欧式典雅, 糖果卡通, 赛博霓虹, 森系柔和.
[[nodiscard]] std::vector<ThemeConfig> CreateDefaultThemes();
[[nodiscard]] std::vector<SceneProfile> CreateDefaultProfiles();

// FR-094: Precomputes a static frosted-glass backdrop tile (0% idle CPU, 0 FPS GPU overhead).
[[nodiscard]] StaticBackdropTile ComputeStaticBlurredBackdropTile(
    const std::filesystem::path& wallpaperPath,
    int32_t screenW,
    int32_t screenH,
    int32_t cropX,
    int32_t cropY,
    int32_t cropW,
    int32_t cropH,
    int32_t blurRadiusPx,
    uint32_t tintArgb,
    float tintOpacity);

}  // namespace deskmaster::theme
