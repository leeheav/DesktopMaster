#include "deskmaster/theme_profile.h"

#include <windows.h>
#include <wincodec.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace deskmaster::theme {

namespace {

void BoxBlurPass(
    const std::vector<uint8_t>& src,
    std::vector<uint8_t>& tmp,
    std::vector<uint8_t>& dst,
    int w,
    int h,
    int radius) {
    if (radius <= 0 || w <= 0 || h <= 0) {
        dst = src;
        return;
    }
    const int div = radius * 2 + 1;

    for (int y = 0; y < h; ++y) {
        const size_t rowOff = static_cast<size_t>(y) * static_cast<size_t>(w) * 4u;
        int sum[4] = {0, 0, 0, 0};
        for (int i = -radius; i <= radius; ++i) {
            const int x = std::clamp(i, 0, w - 1);
            const size_t p = rowOff + static_cast<size_t>(x) * 4u;
            sum[0] += src[p + 0];
            sum[1] += src[p + 1];
            sum[2] += src[p + 2];
            sum[3] += src[p + 3];
        }
        for (int x = 0; x < w; ++x) {
            const size_t outP = rowOff + static_cast<size_t>(x) * 4u;
            tmp[outP + 0] = static_cast<uint8_t>(sum[0] / div);
            tmp[outP + 1] = static_cast<uint8_t>(sum[1] / div);
            tmp[outP + 2] = static_cast<uint8_t>(sum[2] / div);
            tmp[outP + 3] = static_cast<uint8_t>(sum[3] / div);

            const int xRem = std::clamp(x - radius, 0, w - 1);
            const int xAdd = std::clamp(x + radius + 1, 0, w - 1);
            const size_t pRem = rowOff + static_cast<size_t>(xRem) * 4u;
            const size_t pAdd = rowOff + static_cast<size_t>(xAdd) * 4u;
            for (int c = 0; c < 4; ++c) {
                sum[c] += static_cast<int>(src[pAdd + c]) - static_cast<int>(src[pRem + c]);
            }
        }
    }

    for (int x = 0; x < w; ++x) {
        int sum[4] = {0, 0, 0, 0};
        for (int i = -radius; i <= radius; ++i) {
            const int y = std::clamp(i, 0, h - 1);
            const size_t p = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            sum[0] += tmp[p + 0];
            sum[1] += tmp[p + 1];
            sum[2] += tmp[p + 2];
            sum[3] += tmp[p + 3];
        }
        for (int y = 0; y < h; ++y) {
            const size_t outP = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            dst[outP + 0] = static_cast<uint8_t>(sum[0] / div);
            dst[outP + 1] = static_cast<uint8_t>(sum[1] / div);
            dst[outP + 2] = static_cast<uint8_t>(sum[2] / div);
            dst[outP + 3] = static_cast<uint8_t>(sum[3] / div);

            const int yRem = std::clamp(y - radius, 0, h - 1);
            const int yAdd = std::clamp(y + radius + 1, 0, h - 1);
            const size_t pRem = (static_cast<size_t>(yRem) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            const size_t pAdd = (static_cast<size_t>(yAdd) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4u;
            for (int c = 0; c < 4; ++c) {
                sum[c] += static_cast<int>(tmp[pAdd + c]) - static_cast<int>(tmp[pRem + c]);
            }
        }
    }
}

}  // namespace

bool IsSystemLightThemeEnabled() noexcept {
    DWORD val = 0;
    DWORD size = sizeof(val);
    const LSTATUS st = RegGetValueW(
        HKEY_CURRENT_USER,
        L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &val,
        &size);
    return (st == ERROR_SUCCESS) ? (val != 0) : false;
}

ThemeConfig ResolveEffectiveTheme(const ThemeConfig& raw) {
    if (raw.colorMode != ColorMode::FollowSystem) {
        return raw;
    }
    ThemeConfig resolved = raw;
    if (IsSystemLightThemeEnabled()) {
        resolved.colorMode = ColorMode::Light;
        resolved.groupBackgroundArgb = 0xB8F5F8FCu;
        resolved.titleBarBackgroundArgb = 0x55FFFFFFu;
        resolved.groupBorderArgb = 0x80FFFFFFu;
        resolved.textArgb = 0xF5141A24u;
        resolved.subTextArgb = 0xC8425066u;
    } else {
        resolved.colorMode = ColorMode::Dark;
    }
    return resolved;
}

std::vector<ThemeConfig> CreateDefaultThemes() {
    // 1. iOS 液态玻璃 (Default flagship look!)
    ThemeConfig liquid{};
    liquid.id = "theme-ios-liquid-glass";
    liquid.name = "iOS 液态玻璃";
    liquid.description = "通透流体磨砂 · 镜面高光边框 · 灵动胶囊标题";
    liquid.colorMode = ColorMode::Dark;
    liquid.visualStyle = ThemeVisualStyle::IosLiquidGlass;
    liquid.groupBackgroundArgb = 0x48102038u;
    liquid.titleBarBackgroundArgb = 0x24FFFFFFu;
    liquid.groupBorderArgb = 0x99FFFFFFu;
    liquid.accentArgb = 0xFF66C2FFu;
    liquid.textArgb = 0xFCFFFFFFu;
    liquid.subTextArgb = 0xDCE4F0FFu;
    liquid.groupCornerRadiusDip = 22.0f;
    liquid.borderThicknessDip = 1.35f;
    liquid.staticBlurEnabled = true;
    liquid.staticBlurRadiusPx = 18;
    liquid.staticBlurTintOpacity = 0.28f;

    // 2. 极简浅白 (简洁风格)
    ThemeConfig minimal{};
    minimal.id = "theme-minimal-clean";
    minimal.name = "极简浅白";
    minimal.description = "清爽留白 · 通透白霜 · 专注办公百搭";
    minimal.colorMode = ColorMode::Light;
    minimal.visualStyle = ThemeVisualStyle::MinimalClean;
    minimal.groupBackgroundArgb = 0xD2F7F9FCu;
    minimal.titleBarBackgroundArgb = 0x70FFFFFFu;
    minimal.groupBorderArgb = 0x55FFFFFFu;
    minimal.accentArgb = 0xFF2563EBu;
    minimal.textArgb = 0xF51A202Cu;
    minimal.subTextArgb = 0xC84A5568u;
    minimal.groupCornerRadiusDip = 16.0f;
    minimal.borderThicknessDip = 1.0f;
    minimal.staticBlurEnabled = true;
    minimal.staticBlurRadiusPx = 14;
    minimal.staticBlurTintOpacity = 0.72f;

    // 3. 欧式典雅 (欧式风格)
    ThemeConfig european{};
    european.id = "theme-european-classic";
    european.name = "欧式典雅";
    european.description = "香槟金双框 · 古典角饰 · 丝绒深蓝底蕴";
    european.colorMode = ColorMode::Dark;
    european.visualStyle = ThemeVisualStyle::EuropeanClassic;
    european.groupBackgroundArgb = 0xDC161926u;
    european.titleBarBackgroundArgb = 0xEE1E2233u;
    european.groupBorderArgb = 0xE8D4AF37u;
    european.accentArgb = 0xFFE6C875u;
    european.textArgb = 0xFAF6ECCFu;
    european.subTextArgb = 0xD8D4C29Au;
    european.groupCornerRadiusDip = 8.0f;
    european.borderThicknessDip = 1.6f;
    european.fontFamily = L"KaiTi";
    european.titleFontSizeDip = 15.0f;
    european.itemFontSizeDip = 12.0f;
    european.staticBlurEnabled = true;
    european.staticBlurRadiusPx = 12;
    european.staticBlurTintOpacity = 0.78f;

    // 4. 糖果卡通 (卡通风格)
    ThemeConfig cartoon{};
    cartoon.id = "theme-cartoon-pop";
    cartoon.name = "糖果卡通";
    cartoon.description = "奶油气泡圆角 · 珊瑚果冻标题 · 俏皮手绘描边";
    cartoon.colorMode = ColorMode::Light;
    cartoon.visualStyle = ThemeVisualStyle::CartoonPop;
    cartoon.groupBackgroundArgb = 0xEEFFF8EFu;
    cartoon.titleBarBackgroundArgb = 0xFFFF7A8Au;
    cartoon.groupBorderArgb = 0xFF47374Eu;
    cartoon.accentArgb = 0xFFFF7A8Au;
    cartoon.textArgb = 0xFF3E2D45u;
    cartoon.subTextArgb = 0xCC6B5874u;
    cartoon.groupCornerRadiusDip = 24.0f;
    cartoon.borderThicknessDip = 2.4f;
    cartoon.titleFontSizeDip = 14.0f;
    cartoon.staticBlurEnabled = false;
    cartoon.staticBlurRadiusPx = 8;
    cartoon.staticBlurTintOpacity = 0.85f;

    // 5. 赛博霓虹 (暗夜流光)
    ThemeConfig cyber{};
    cyber.id = "theme-cyber-neon";
    cyber.name = "赛博霓虹";
    cyber.description = "暗夜黑曜玻璃 · 青紫流光边框 · 未来科技感";
    cyber.colorMode = ColorMode::Dark;
    cyber.visualStyle = ThemeVisualStyle::CyberNeon;
    cyber.groupBackgroundArgb = 0xD20B0F1Cu;
    cyber.titleBarBackgroundArgb = 0xE610182Eu;
    cyber.groupBorderArgb = 0xE000E5FFu;
    cyber.accentArgb = 0xFF00F0FFu;
    cyber.textArgb = 0xFAECF9FFu;
    cyber.subTextArgb = 0xD080D8FFu;
    cyber.groupCornerRadiusDip = 12.0f;
    cyber.borderThicknessDip = 1.6f;
    cyber.staticBlurEnabled = true;
    cyber.staticBlurRadiusPx = 14;
    cyber.staticBlurTintOpacity = 0.72f;

    // 6. 森系柔和 (自然护眼)
    ThemeConfig sage{};
    sage.id = "theme-nordic-sage";
    sage.name = "森系柔和";
    sage.description = "淡雅青雾亚麻 · 自然舒缓配色 · 久看护眼";
    sage.colorMode = ColorMode::Light;
    sage.visualStyle = ThemeVisualStyle::NordicSage;
    sage.groupBackgroundArgb = 0xCCEAF2ECu;
    sage.titleBarBackgroundArgb = 0xD83D6B59u;
    sage.groupBorderArgb = 0x703D6B59u;
    sage.accentArgb = 0xFF3D6B59u;
    sage.textArgb = 0xF51F332Au;
    sage.subTextArgb = 0xC84A6357u;
    sage.groupCornerRadiusDip = 18.0f;
    sage.borderThicknessDip = 1.25f;
    sage.staticBlurEnabled = true;
    sage.staticBlurRadiusPx = 16;
    sage.staticBlurTintOpacity = 0.68f;

    return {liquid, minimal, european, cartoon, cyber, sage};
}

std::vector<SceneProfile> CreateDefaultProfiles() {
    SceneProfile work{};
    work.id = "profile-work";
    work.name = "工作高效模式";
    work.hotkeyLabel = "Ctrl+Alt+1";
    work.hotkeyVk = '1';
    work.themeId = "theme-ios-liquid-glass";
    work.hideAllFences = false;

    SceneProfile game{};
    game.id = "profile-game";
    game.name = "游戏免打扰模式";
    game.hotkeyLabel = "Ctrl+Alt+2";
    game.hotkeyVk = '2';
    game.themeId = "theme-cyber-neon";
    game.hideAllFences = true;

    SceneProfile present{};
    present.id = "profile-present";
    present.name = "投屏演示模式";
    present.hotkeyLabel = "Ctrl+Alt+3";
    present.hotkeyVk = '3';
    present.themeId = "theme-minimal-clean";
    present.hideAllFences = false;
    present.hiddenGroupIds = {"grp-files", "grp-images", "grp-archives"};

    return {work, game, present};
}

StaticBackdropTile ComputeStaticBlurredBackdropTile(
    const std::filesystem::path& wallpaperPath,
    int32_t screenW,
    int32_t screenH,
    int32_t cropX,
    int32_t cropY,
    int32_t cropW,
    int32_t cropH,
    int32_t blurRadiusPx,
    uint32_t tintArgb,
    float tintOpacity) {
    StaticBackdropTile tile{};
    std::error_code ec;
    if (wallpaperPath.empty() || !std::filesystem::exists(wallpaperPath, ec) ||
        screenW <= 0 || screenH <= 0 || cropW <= 4 || cropH <= 4) {
        return tile;
    }

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool comOwned = SUCCEEDED(comHr);
    auto uninitCom = wil::scope_exit([&] {
        if (comOwned) {
            CoUninitialize();
        }
    });

    wil::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        return tile;
    }
    wil::com_ptr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(
            wallpaperPath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder))) {
        return tile;
    }
    wil::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        return tile;
    }

    UINT imgW = 0;
    UINT imgH = 0;
    if (FAILED(frame->GetSize(&imgW, &imgH)) || imgW == 0 || imgH == 0) {
        return tile;
    }

    const double scaleX = static_cast<double>(imgW) / static_cast<double>(screenW);
    const double scaleY = static_cast<double>(imgH) / static_cast<double>(screenH);
    const int srcX = std::clamp(static_cast<int>(std::round(cropX * scaleX)), 0, static_cast<int>(imgW) - 1);
    const int srcY = std::clamp(static_cast<int>(std::round(cropY * scaleY)), 0, static_cast<int>(imgH) - 1);
    const int srcW = std::clamp(static_cast<int>(std::round(cropW * scaleX)), 1, static_cast<int>(imgW) - srcX);
    const int srcH = std::clamp(static_cast<int>(std::round(cropH * scaleY)), 1, static_cast<int>(imgH) - srcY);

    wil::com_ptr<IWICBitmapClipper> clipper;
    WICRect clipRc{srcX, srcY, srcW, srcH};
    if (FAILED(wic->CreateBitmapClipper(&clipper)) || FAILED(clipper->Initialize(frame.get(), &clipRc))) {
        return tile;
    }

    const UINT tileW = std::max(8u, static_cast<UINT>(cropW / 2));
    const UINT tileH = std::max(8u, static_cast<UINT>(cropH / 2));
    wil::com_ptr<IWICBitmapScaler> scaler;
    if (FAILED(wic->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(clipper.get(), tileW, tileH, WICBitmapInterpolationModeFant))) {
        return tile;
    }

    wil::com_ptr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(
            scaler.get(),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeMedianCut))) {
        return tile;
    }

    const size_t bufBytes = static_cast<size_t>(tileW) * static_cast<size_t>(tileH) * 4u;
    std::vector<uint8_t> bufA(bufBytes);
    std::vector<uint8_t> bufTmp(bufBytes);
    std::vector<uint8_t> bufB(bufBytes);
    if (FAILED(converter->CopyPixels(nullptr, tileW * 4u, static_cast<UINT>(bufBytes), bufA.data()))) {
        return tile;
    }

    const int halfRad = std::clamp(blurRadiusPx / 2, 1, 24);
    BoxBlurPass(bufA, bufTmp, bufB, static_cast<int>(tileW), static_cast<int>(tileH), halfRad);
    BoxBlurPass(bufB, bufTmp, bufA, static_cast<int>(tileW), static_cast<int>(tileH), halfRad);
    BoxBlurPass(bufA, bufTmp, bufB, static_cast<int>(tileW), static_cast<int>(tileH), halfRad);

    // Subtle brightness/saturation lift for luminous Liquid Glass feel + theme tint blend
    const float alpha = std::clamp(tintOpacity, 0.0f, 0.92f);
    const float invAlpha = 1.0f - alpha;
    const float tR = static_cast<float>((tintArgb >> 16) & 0xFFu);
    const float tG = static_cast<float>((tintArgb >> 8) & 0xFFu);
    const float tB = static_cast<float>(tintArgb & 0xFFu);

    for (size_t i = 0; i < bufBytes; i += 4) {
        bufB[i + 0] = static_cast<uint8_t>(std::clamp(bufB[i + 0] * invAlpha + tB * alpha, 0.0f, 255.0f));
        bufB[i + 1] = static_cast<uint8_t>(std::clamp(bufB[i + 1] * invAlpha + tG * alpha, 0.0f, 255.0f));
        bufB[i + 2] = static_cast<uint8_t>(std::clamp(bufB[i + 2] * invAlpha + tR * alpha, 0.0f, 255.0f));
        bufB[i + 3] = 255;
    }

    tile.width = tileW;
    tile.height = tileH;
    tile.bgraPremultiplied = std::move(bufB);
    return tile;
}

}  // namespace deskmaster::theme
