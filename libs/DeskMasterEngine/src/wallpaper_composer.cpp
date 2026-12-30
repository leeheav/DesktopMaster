#include "deskmaster/wallpaper_composer.h"

#include <d2d1.h>
#include <shellscalingapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <wil/com.h>
#include <wil/resource.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace deskmaster::wallpaper {

namespace {

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) {
        return {};
    }
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return {};
    }
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

D2D1_COLOR_F ArgbToColorF(uint32_t argb) noexcept {
    const float a = static_cast<float>((argb >> 24) & 0xFFu) / 255.0f;
    const float r = static_cast<float>((argb >> 16) & 0xFFu) / 255.0f;
    const float g = static_cast<float>((argb >> 8) & 0xFFu) / 255.0f;
    const float b = static_cast<float>(argb & 0xFFu) / 255.0f;
    return D2D1::ColorF(r, g, b, a);
}

uint32_t ParseArgbHex(const std::string& hex, uint32_t fallback) noexcept {
    if (hex.empty()) {
        return fallback;
    }
    std::string s = hex;
    if (!s.empty() && s[0] == '#') {
        s.erase(s.begin());
    }
    if (s.size() == 6) {
        s = "FF" + s;
    }
    if (s.size() != 8) {
        return fallback;
    }
    try {
        return static_cast<uint32_t>(std::stoul(s, nullptr, 16));
    } catch (...) {
        return fallback;
    }
}

uint64_t Fnv1a64(std::string_view data) noexcept {
    uint64_t h = 14695981039346656037ull;
    for (unsigned char c : data) {
        h ^= c;
        h *= 1099511628211ull;
    }
    return h;
}

WICBitmapTransformOptions QueryExifTransform(IWICBitmapFrameDecode* frame) {
    if (frame == nullptr) {
        return WICBitmapTransformRotate0;
    }
    wil::com_ptr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader)) || !reader) {
        return WICBitmapTransformRotate0;
    }

    PROPVARIANT val;
    PropVariantInit(&val);
    auto clearVal = wil::scope_exit([&] { PropVariantClear(&val); });

    HRESULT hr = reader->GetMetadataByName(L"/app1/ifd/{ushort=274}", &val);
    if (FAILED(hr)) {
        hr = reader->GetMetadataByName(L"/ifd/{ushort=274}", &val);
    }
    if (FAILED(hr) || val.vt != VT_UI2) {
        return WICBitmapTransformRotate0;
    }

    switch (val.uiVal) {
        case 2:
            return WICBitmapTransformFlipHorizontal;
        case 3:
            return WICBitmapTransformRotate180;
        case 4:
            return WICBitmapTransformFlipVertical;
        case 5:
            return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
        case 6:
            return WICBitmapTransformRotate90;
        case 7:
            return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
        case 8:
            return WICBitmapTransformRotate270;
        default:
            return WICBitmapTransformRotate0;
    }
}

// Pull-based streaming decode + EXIF rotation + Fant downsample directly to target draw bounds
// so 4K/8K source images NEVER allocate full unscaled RGBA buffers in memory.
wil::com_ptr<ID2D1Bitmap> DecodeAndScaleAreaImage(
    IWICImagingFactory* wic,
    ID2D1RenderTarget* rt,
    const std::wstring& imagePath,
    float areaW,
    float areaH,
    FitMode fitMode,
    float zoom,
    UINT& outScaledW,
    UINT& outScaledH) {
    if (imagePath.empty() || areaW < 1.0f || areaH < 1.0f) {
        return nullptr;
    }

    wil::com_ptr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(
            imagePath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)) ||
        !decoder) {
        return nullptr;
    }

    wil::com_ptr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame)) || !frame) {
        return nullptr;
    }

    wil::com_ptr<IWICBitmapSource> source = frame;
    const WICBitmapTransformOptions orient = QueryExifTransform(frame.get());
    if (orient != WICBitmapTransformRotate0) {
        wil::com_ptr<IWICBitmapFlipRotator> rotator;
        if (SUCCEEDED(wic->CreateBitmapFlipRotator(&rotator)) &&
            SUCCEEDED(rotator->Initialize(source.get(), orient))) {
            source = rotator;
        }
    }

    UINT srcW = 0;
    UINT srcH = 0;
    if (FAILED(source->GetSize(&srcW, &srcH)) || srcW == 0 || srcH == 0) {
        return nullptr;
    }

    const float clampedZoom = std::clamp(zoom, 1.0f, 4.0f);
    float dstW = areaW;
    float dstH = areaH;

    if (fitMode == FitMode::Fill) {
        const float scale = std::max(areaW / static_cast<float>(srcW), areaH / static_cast<float>(srcH)) * clampedZoom;
        dstW = static_cast<float>(srcW) * scale;
        dstH = static_cast<float>(srcH) * scale;
    } else if (fitMode == FitMode::Fit) {
        const float scale = std::min(areaW / static_cast<float>(srcW), areaH / static_cast<float>(srcH));
        dstW = static_cast<float>(srcW) * scale;
        dstH = static_cast<float>(srcH) * scale;
    } else if (fitMode == FitMode::Stretch) {
        dstW = areaW;
        dstH = areaH;
    } else if (fitMode == FitMode::Tile) {
        // Cap individual tile bitmap to area bounds so huge 8K tile images don't spike RAM
        const float downScale = std::min(1.0f, std::min(areaW / static_cast<float>(srcW), areaH / static_cast<float>(srcH)));
        dstW = static_cast<float>(srcW) * downScale;
        dstH = static_cast<float>(srcH) * downScale;
    }

    outScaledW = std::max(1u, static_cast<UINT>(std::round(dstW)));
    outScaledH = std::max(1u, static_cast<UINT>(std::round(dstH)));

    // Only scale when dimensions differ (Fant interpolation is optimal for high-ratio downsampling)
    if (outScaledW != srcW || outScaledH != srcH) {
        wil::com_ptr<IWICBitmapScaler> scaler;
        const WICBitmapInterpolationMode interp =
            (outScaledW < srcW || outScaledH < srcH) ? WICBitmapInterpolationModeFant : WICBitmapInterpolationModeCubic;
        if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(source.get(), outScaledW, outScaledH, interp))) {
            source = scaler;
        }
    }

    wil::com_ptr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter)) ||
        FAILED(converter->Initialize(
            source.get(),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeMedianCut))) {
        return nullptr;
    }

    wil::com_ptr<ID2D1Bitmap> d2dBitmap;
    if (FAILED(rt->CreateBitmapFromWicBitmap(converter.get(), nullptr, &d2dBitmap))) {
        return nullptr;
    }
    return d2dBitmap;
}

bool EncodeWicBitmapToPngAtomic(IWICImagingFactory* wic, IWICBitmap* bitmap, const std::filesystem::path& outputPath) {
    std::error_code ec;
    if (outputPath.has_parent_path()) {
        std::filesystem::create_directories(outputPath.parent_path(), ec);
    }

    std::filesystem::path tmpPath = outputPath;
    tmpPath += L".tmp";

    {
        wil::com_ptr<IWICStream> stream;
        if (FAILED(wic->CreateStream(&stream)) ||
            FAILED(stream->InitializeFromFilename(tmpPath.c_str(), GENERIC_WRITE))) {
            return false;
        }

        wil::com_ptr<IWICBitmapEncoder> encoder;
        if (FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
            FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache))) {
            return false;
        }

        wil::com_ptr<IWICBitmapFrameEncode> frameEncode;
        wil::com_ptr<IPropertyBag2> props;
        if (FAILED(encoder->CreateNewFrame(&frameEncode, &props)) ||
            FAILED(frameEncode->Initialize(props.get()))) {
            return false;
        }

        UINT w = 0;
        UINT h = 0;
        bitmap->GetSize(&w, &h);
        if (FAILED(frameEncode->SetSize(w, h))) {
            return false;
        }
        WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGRA;
        (void)frameEncode->SetPixelFormat(&pf);
        if (FAILED(frameEncode->WriteSource(bitmap, nullptr)) ||
            FAILED(frameEncode->Commit()) ||
            FAILED(encoder->Commit())) {
            return false;
        }
    }

    if (!MoveFileExW(tmpPath.c_str(), outputPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        std::filesystem::remove(tmpPath, ec);
        return false;
    }
    return true;
}

}  // namespace

std::vector<WallpaperAreaSpec> CreateWallpaperTemplateAreas(const std::string& templateId) {
    if (templateId == "2-split-h") {
        return {
            {.areaId = "area-1", .x = 0.0f, .y = 0.0f, .w = 0.5f, .h = 1.0f},
            {.areaId = "area-2", .x = 0.5f, .y = 0.0f, .w = 0.5f, .h = 1.0f},
        };
    }
    if (templateId == "2-split-v") {
        return {
            {.areaId = "area-1", .x = 0.0f, .y = 0.0f, .w = 1.0f, .h = 0.5f},
            {.areaId = "area-2", .x = 0.0f, .y = 0.5f, .w = 1.0f, .h = 0.5f},
        };
    }
    if (templateId == "3-asymmetric") {
        return {
            {.areaId = "area-1", .x = 0.0f, .y = 0.0f, .w = 0.35f, .h = 1.0f},
            {.areaId = "area-2", .x = 0.35f, .y = 0.0f, .w = 0.65f, .h = 0.55f},
            {.areaId = "area-3", .x = 0.35f, .y = 0.55f, .w = 0.65f, .h = 0.45f},
        };
    }
    if (templateId == "4-quad") {
        return {
            {.areaId = "area-1", .x = 0.0f, .y = 0.0f, .w = 0.5f, .h = 0.5f},
            {.areaId = "area-2", .x = 0.5f, .y = 0.0f, .w = 0.5f, .h = 0.5f},
            {.areaId = "area-3", .x = 0.0f, .y = 0.5f, .w = 0.5f, .h = 0.5f},
            {.areaId = "area-4", .x = 0.5f, .y = 0.5f, .w = 0.5f, .h = 0.5f},
        };
    }
    if (templateId == "6-grid") {
        std::vector<WallpaperAreaSpec> out;
        for (int r = 0; r < 2; ++r) {
            for (int c = 0; c < 3; ++c) {
                out.push_back(WallpaperAreaSpec{
                    .areaId = "area-" + std::to_string(r * 3 + c + 1),
                    .x = static_cast<float>(c) / 3.0f,
                    .y = static_cast<float>(r) / 2.0f,
                    .w = 1.0f / 3.0f,
                    .h = 0.5f,
                });
            }
        }
        return out;
    }
    // Default "1-full"
    return {
        {.areaId = "area-1", .x = 0.0f, .y = 0.0f, .w = 1.0f, .h = 1.0f},
    };
}

std::string ComputeCanvasCacheKey(const WallpaperCanvasSpec& spec) {
    std::ostringstream oss;
    oss << spec.monitorId << "|" << spec.widthPx << "x" << spec.heightPx << "|"
        << spec.respectTaskbarWorkArea << "|"
        << spec.workAreaLocalPx.x << "," << spec.workAreaLocalPx.y << ","
        << spec.workAreaLocalPx.w << "," << spec.workAreaLocalPx.h << "|"
        << spec.canvasBackgroundArgb << "|" << spec.gutterPx << "|" << spec.areaCornerRadiusPx;

    const size_t count = std::min(spec.areas.size(), kMaxWallpaperAreasPerMonitor);
    for (size_t i = 0; i < count; ++i) {
        const auto& a = spec.areas[i];
        int64_t mtime = 0;
        if (!a.imagePath.empty()) {
            WIN32_FILE_ATTRIBUTE_DATA fad{};
            if (GetFileAttributesExW(a.imagePath.c_str(), GetFileExInfoStandard, &fad)) {
                ULARGE_INTEGER ui{};
                ui.LowPart = fad.ftLastWriteTime.dwLowDateTime;
                ui.HighPart = fad.ftLastWriteTime.dwHighDateTime;
                mtime = static_cast<int64_t>(ui.QuadPart);
            }
        }
        oss << "|A:" << a.x << "," << a.y << "," << a.w << "," << a.h << ","
            << static_cast<int>(a.fitMode) << "," << a.anchorX << "," << a.anchorY << ","
            << a.zoom << "," << a.dimOverlayArgb << "," << WideToUtf8(a.imagePath) << "@" << mtime;
    }

    const uint64_t h1 = Fnv1a64(oss.str());
    const uint64_t h2 = Fnv1a64("DM_WP_SALT_V1:" + oss.str());
    std::ostringstream hex;
    hex << std::hex << std::setw(16) << std::setfill('0') << h1 << std::setw(16) << std::setfill('0') << h2;
    return hex.str();
}

ComposeResult ComposeStaticWallpaper(
    const WallpaperCanvasSpec& spec,
    const std::filesystem::path& outputFilePath) {
    ComposeResult res{};
    const auto t0 = std::chrono::steady_clock::now();

    if (spec.widthPx <= 0 || spec.heightPx <= 0 || spec.widthPx > 15360 || spec.heightPx > 8640) {
        res.errorMessage = "Invalid wallpaper canvas dimensions.";
        return res;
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
        res.errorMessage = "Failed to create WIC Imaging Factory.";
        return res;
    }

    wil::com_ptr<ID2D1Factory> d2dFactory;
    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, IID_PPV_ARGS(&d2dFactory)))) {
        res.errorMessage = "Failed to create Direct2D Factory.";
        return res;
    }

    const UINT canvasW = static_cast<UINT>(spec.widthPx);
    const UINT canvasH = static_cast<UINT>(spec.heightPx);
    wil::com_ptr<IWICBitmap> canvasBitmap;
    if (FAILED(wic->CreateBitmap(canvasW, canvasH, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &canvasBitmap))) {
        res.errorMessage = "Failed to allocate offscreen WIC canvas.";
        return res;
    }

    D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_SOFTWARE,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
        96.0f,
        96.0f);
    wil::com_ptr<ID2D1RenderTarget> rt;
    if (FAILED(d2dFactory->CreateWicBitmapRenderTarget(canvasBitmap.get(), rtProps, &rt))) {
        res.errorMessage = "Failed to create Direct2D WIC render target.";
        return res;
    }

    // Active region bounds (either full monitor or taskbar-safe work area per FR-109)
    float originX = 0.0f;
    float originY = 0.0f;
    float activeW = static_cast<float>(canvasW);
    float activeH = static_cast<float>(canvasH);
    if (spec.respectTaskbarWorkArea && spec.workAreaLocalPx.w > 0 && spec.workAreaLocalPx.h > 0) {
        originX = static_cast<float>(spec.workAreaLocalPx.x);
        originY = static_cast<float>(spec.workAreaLocalPx.y);
        activeW = static_cast<float>(std::min(spec.workAreaLocalPx.w, spec.widthPx));
        activeH = static_cast<float>(std::min(spec.workAreaLocalPx.h, spec.heightPx));
    }

    const float gutter = std::clamp(spec.gutterPx, 0.0f, 96.0f);
    const float halfGutter = gutter * 0.5f;
    const float cornerR = std::clamp(spec.areaCornerRadiusPx, 0.0f, 64.0f);

    rt->BeginDraw();
    rt->Clear(ArgbToColorF(spec.canvasBackgroundArgb));

    const size_t areaCount = std::min(spec.areas.size(), kMaxWallpaperAreasPerMonitor);
    for (size_t i = 0; i < areaCount; ++i) {
        const auto& area = spec.areas[i];
        const float left = originX + area.x * activeW + halfGutter;
        const float top = originY + area.y * activeH + halfGutter;
        const float right = originX + (area.x + area.w) * activeW - halfGutter;
        const float bottom = originY + (area.y + area.h) * activeH - halfGutter;
        const float areaW = right - left;
        const float areaH = bottom - top;
        if (areaW <= 2.0f || areaH <= 2.0f) {
            continue;
        }

        const D2D1_RECT_F areaRect = D2D1::RectF(left, top, right, bottom);
        wil::com_ptr<ID2D1RoundedRectangleGeometry> clipGeom;
        wil::com_ptr<ID2D1Layer> clipLayer;
        bool pushedLayer = false;
        if (cornerR > 0.5f &&
            SUCCEEDED(d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(areaRect, cornerR, cornerR), &clipGeom)) &&
            SUCCEEDED(rt->CreateLayer(nullptr, &clipLayer))) {
            rt->PushLayer(D2D1::LayerParameters(areaRect, clipGeom.get()), clipLayer.get());
            pushedLayer = true;
        } else {
            rt->PushAxisAlignedClip(areaRect, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        }

        // Subtle placeholder fill if area has no image or Fit leaves letterbox bars
        wil::com_ptr<ID2D1SolidColorBrush> slotBrush;
        if (SUCCEEDED(rt->CreateSolidColorBrush(D2D1::ColorF(0.16f, 0.17f, 0.21f, 1.0f), &slotBrush))) {
            rt->FillRectangle(areaRect, slotBrush.get());
        }

        // Pull-based streaming decode + downsample for this area, immediately released at end of loop iteration!
        if (!area.imagePath.empty()) {
            UINT scaledW = 0;
            UINT scaledH = 0;
            auto bmp = DecodeAndScaleAreaImage(
                wic.get(), rt.get(), area.imagePath, areaW, areaH, area.fitMode, area.zoom, scaledW, scaledH);
            if (bmp) {
                if (area.fitMode == FitMode::Tile && scaledW > 0 && scaledH > 0) {
                    const float tw = static_cast<float>(scaledW);
                    const float th = static_cast<float>(scaledH);
                    for (float ty = top; ty < bottom; ty += th) {
                        for (float tx = left; tx < right; tx += tw) {
                            rt->DrawBitmap(bmp.get(), D2D1::RectF(tx, ty, tx + tw, ty + th));
                        }
                    }
                } else {
                    const float drawW = static_cast<float>(scaledW);
                    const float drawH = static_cast<float>(scaledH);
                    const float ax = std::clamp(area.anchorX, 0.0f, 1.0f);
                    const float ay = std::clamp(area.anchorY, 0.0f, 1.0f);
                    const float drawLeft = left + (areaW - drawW) * ax;
                    const float drawTop = top + (areaH - drawH) * ay;
                    rt->DrawBitmap(
                        bmp.get(),
                        D2D1::RectF(drawLeft, drawTop, drawLeft + drawW, drawTop + drawH),
                        1.0f,
                        D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
            }
        }

        // Optional per-area dimming overlay (FR-108)
        if (((area.dimOverlayArgb >> 24) & 0xFFu) > 0u) {
            wil::com_ptr<ID2D1SolidColorBrush> dimBrush;
            if (SUCCEEDED(rt->CreateSolidColorBrush(ArgbToColorF(area.dimOverlayArgb), &dimBrush))) {
                rt->FillRectangle(areaRect, dimBrush.get());
            }
        }

        if (pushedLayer) {
            rt->PopLayer();
        } else {
            rt->PopAxisAlignedClip();
        }
    }

    if (FAILED(rt->EndDraw())) {
        res.errorMessage = "Direct2D EndDraw failed during wallpaper composition.";
        return res;
    }

    // Release Direct2D render target BEFORE encoding WIC bitmap to minimize peak memory
    rt.reset();

    if (!EncodeWicBitmapToPngAtomic(wic.get(), canvasBitmap.get(), outputFilePath)) {
        res.errorMessage = "Failed to encode composed wallpaper PNG atomically.";
        return res;
    }

    canvasBitmap.reset();
    std::error_code ec;
    res.fileBytes = static_cast<int64_t>(std::filesystem::file_size(outputFilePath, ec));
    res.cacheKey = ComputeCanvasCacheKey(spec);
    res.outputPath = outputFilePath;
    res.ok = true;
    const auto t1 = std::chrono::steady_clock::now();
    res.elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return res;
}

ComposeResult ComposeOrGetCachedWallpaper(
    const WallpaperCanvasSpec& spec,
    const std::filesystem::path& cacheDir,
    const db::Database* db) {
    const std::string key = ComputeCanvasCacheKey(spec);
    std::error_code ec;

    if (db != nullptr && db->IsOpen()) {
        if (const auto hit = db->FindWallpaperCache(key); hit.has_value()) {
            const std::filesystem::path cachedPath(Utf8ToWide(hit->filePath));
            if (std::filesystem::exists(cachedPath, ec)) {
                return ComposeResult{
                    .ok = true,
                    .cacheHit = true,
                    .cacheKey = key,
                    .outputPath = cachedPath,
                    .fileBytes = hit->byteSize,
                    .elapsedMs = 0.0,
                };
            }
        }
    }

    const std::filesystem::path outPath = cacheDir / L"wallpapers" / (Utf8ToWide(key) + L".png");
    auto res = ComposeStaticWallpaper(spec, outPath);
    if (res.ok && db != nullptr && db->IsOpen()) {
        (void)db->UpsertWallpaperCache(db::WallpaperCacheRecord{
            .cacheKey = key,
            .monitorId = spec.monitorId,
            .filePath = WideToUtf8(outPath.wstring()),
            .byteSize = res.fileBytes,
            .isActiveLock = false,
        });
    }
    return res;
}

std::vector<MonitorDescriptor> EnumerateMonitors() {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool comOwned = SUCCEEDED(comHr);
    auto uninitCom = wil::scope_exit([&] {
        if (comOwned) {
            CoUninitialize();
        }
    });

    std::vector<MonitorDescriptor> result;
    wil::com_ptr<IDesktopWallpaper> dw;
    if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw))) && dw) {
        UINT count = 0;
        if (SUCCEEDED(dw->GetMonitorDevicePathCount(&count))) {
            for (UINT i = 0; i < count; ++i) {
                wil::unique_cotaskmem_string monId;
                if (FAILED(dw->GetMonitorDevicePathAt(i, &monId)) || !monId) {
                    continue;
                }
                RECT rc{};
                if (FAILED(dw->GetMonitorRECT(monId.get(), &rc))) {
                    continue;
                }
                POINT center{(rc.left + rc.right) / 2, (rc.top + rc.bottom) / 2};
                HMONITOR hMon = MonitorFromPoint(center, MONITOR_DEFAULTTONEAREST);

                MONITORINFO mi{};
                mi.cbSize = sizeof(mi);
                GetMonitorInfoW(hMon, &mi);

                UINT dpiX = 96;
                UINT dpiY = 96;
                (void)GetDpiForMonitor(hMon, MDT_EFFECTIVE_DPI, &dpiX, &dpiY);

                MonitorDescriptor desc{};
                desc.monitorId = WideToUtf8(monId.get());
                desc.isPrimary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
                desc.friendlyName = "显示器 " + std::to_string(i + 1) + (desc.isPrimary ? " (主屏)" : "");
                desc.screenRect = RectPx{rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top};
                desc.workAreaRect = RectPx{
                    mi.rcWork.left - rc.left,
                    mi.rcWork.top - rc.top,
                    mi.rcWork.right - mi.rcWork.left,
                    mi.rcWork.bottom - mi.rcWork.top,
                };
                desc.dpi = dpiX;
                result.push_back(std::move(desc));
            }
        }
    }

    if (result.empty()) {
        RECT work{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
        const int w = GetSystemMetrics(SM_CXSCREEN);
        const int h = GetSystemMetrics(SM_CYSCREEN);
        result.push_back(MonitorDescriptor{
            .monitorId = "default-primary",
            .friendlyName = "主显示器",
            .isPrimary = true,
            .screenRect = RectPx{0, 0, w, h},
            .workAreaRect = RectPx{work.left, work.top, work.right - work.left, work.bottom - work.top},
            .dpi = 96,
        });
    }
    return result;
}

OriginalWallpaperSnapshot CaptureSystemWallpaper(const std::string& monitorId) {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool comOwned = SUCCEEDED(comHr);
    auto uninitCom = wil::scope_exit([&] {
        if (comOwned) {
            CoUninitialize();
        }
    });

    OriginalWallpaperSnapshot snap{};
    snap.monitorId = monitorId;

    wil::com_ptr<IDesktopWallpaper> dw;
    if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw))) && dw) {
        const std::wstring wMonId = Utf8ToWide(monitorId);
        wil::unique_cotaskmem_string wp;
        const wchar_t* monPtr = (wMonId.empty() || monitorId == "default-primary") ? nullptr : wMonId.c_str();
        if (SUCCEEDED(dw->GetWallpaper(monPtr, &wp)) && wp) {
            snap.wallpaperPath = wp.get();
        }
        DESKTOP_WALLPAPER_POSITION pos = DWPOS_FILL;
        if (SUCCEEDED(dw->GetPosition(&pos))) {
            snap.position = static_cast<int32_t>(pos);
        }
    }
    return snap;
}

bool ApplySystemWallpaper(
    const std::string& monitorId,
    const std::filesystem::path& imagePath,
    const db::Database* db,
    const std::string& activeCacheKey) {
    std::error_code ec;
    if (imagePath.empty() || !std::filesystem::exists(imagePath, ec)) {
        return false;
    }

    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool comOwned = SUCCEEDED(comHr);
    auto uninitCom = wil::scope_exit([&] {
        if (comOwned) {
            CoUninitialize();
        }
    });

    wil::com_ptr<IDesktopWallpaper> dw;
    if (FAILED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw))) || !dw) {
        return false;
    }

    const std::wstring wMonId = Utf8ToWide(monitorId);
    const wchar_t* monPtr = (wMonId.empty() || monitorId == "default-primary") ? nullptr : wMonId.c_str();
    if (FAILED(dw->SetWallpaper(monPtr, imagePath.c_str()))) {
        return false;
    }
    (void)dw->SetPosition(DWPOS_FILL);

    if (db != nullptr && db->IsOpen() && !activeCacheKey.empty()) {
        (void)db->MarkActiveWallpaperForMonitor(monitorId, activeCacheKey);
    }
    return true;
}

bool RestoreSystemWallpaper(const OriginalWallpaperSnapshot& snapshot) {
    if (snapshot.wallpaperPath.empty()) {
        return false;
    }
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    const bool comOwned = SUCCEEDED(comHr);
    auto uninitCom = wil::scope_exit([&] {
        if (comOwned) {
            CoUninitialize();
        }
    });

    wil::com_ptr<IDesktopWallpaper> dw;
    if (FAILED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw))) || !dw) {
        return false;
    }
    const std::wstring wMonId = Utf8ToWide(snapshot.monitorId);
    const wchar_t* monPtr = (wMonId.empty() || snapshot.monitorId == "default-primary") ? nullptr : wMonId.c_str();
    if (FAILED(dw->SetWallpaper(monPtr, snapshot.wallpaperPath.c_str()))) {
        return false;
    }
    (void)dw->SetPosition(static_cast<DESKTOP_WALLPAPER_POSITION>(snapshot.position));
    return true;
}

bool ParseCanvasSpecFromJson(const std::string& jsonStr, WallpaperCanvasSpec& outSpec) {
    try {
        const auto root = nlohmann::json::parse(jsonStr);
        if (!root.is_object()) {
            return false;
        }
        WallpaperCanvasSpec spec{};
        spec.monitorId = root.value("monitorId", std::string{"default-primary"});
        spec.widthPx = root.value("widthPx", 1920);
        spec.heightPx = root.value("heightPx", 1080);
        spec.respectTaskbarWorkArea = root.value("respectTaskbarWorkArea", true);
        if (root.contains("workAreaLocalPx") && root["workAreaLocalPx"].is_object()) {
            const auto& wa = root["workAreaLocalPx"];
            spec.workAreaLocalPx = RectPx{
                wa.value("x", 0),
                wa.value("y", 0),
                wa.value("w", spec.widthPx),
                wa.value("h", spec.heightPx),
            };
        } else {
            spec.workAreaLocalPx = RectPx{0, 0, spec.widthPx, spec.heightPx};
        }
        spec.canvasBackgroundArgb = ParseArgbHex(root.value("canvasBackgroundArgb", std::string{"#FF121318"}), 0xFF121318u);
        spec.gutterPx = root.value("gutterPx", 10.0f);
        spec.areaCornerRadiusPx = root.value("areaCornerRadiusPx", 12.0f);

        if (root.contains("areas") && root["areas"].is_array()) {
            for (const auto& a : root["areas"]) {
                if (!a.is_object() || spec.areas.size() >= kMaxWallpaperAreasPerMonitor) {
                    break;
                }
                WallpaperAreaSpec area{};
                area.areaId = a.value("areaId", std::string{"area"});
                area.x = a.value("x", 0.0f);
                area.y = a.value("y", 0.0f);
                area.w = a.value("w", 1.0f);
                area.h = a.value("h", 1.0f);
                area.imagePath = Utf8ToWide(a.value("imagePath", std::string{}));
                const std::string fit = a.value("fitMode", std::string{"fill"});
                if (fit == "fit") {
                    area.fitMode = FitMode::Fit;
                } else if (fit == "stretch") {
                    area.fitMode = FitMode::Stretch;
                } else if (fit == "tile") {
                    area.fitMode = FitMode::Tile;
                } else {
                    area.fitMode = FitMode::Fill;
                }
                area.anchorX = a.value("anchorX", 0.5f);
                area.anchorY = a.value("anchorY", 0.5f);
                area.zoom = a.value("zoom", 1.0f);
                area.dimOverlayArgb = ParseArgbHex(a.value("dimOverlayArgb", std::string{"#00000000"}), 0x00000000u);
                spec.areas.push_back(std::move(area));
            }
        }
        outSpec = std::move(spec);
        return true;
    } catch (...) {
        return false;
    }
}

}  // namespace deskmaster::wallpaper
