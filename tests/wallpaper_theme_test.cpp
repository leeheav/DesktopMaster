#include "deskmaster/database.h"
#include "deskmaster/engine_capi.h"
#include "deskmaster/theme_profile.h"
#include "deskmaster/wallpaper_composer.h"

#include <windows.h>
#include <wincodec.h>
#include <wil/com.h>
#include <wil/resource.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

namespace {

class ScopedTempDir {
public:
    ScopedTempDir() {
        const auto ts = std::chrono::steady_clock::now().time_since_epoch().count();
        m_dir = std::filesystem::temp_directory_path() / (L"deskmaster_m4_test_" + std::to_wstring(ts));
        std::filesystem::create_directories(m_dir);
    }
    ~ScopedTempDir() {
        std::error_code ec;
        std::filesystem::remove_all(m_dir, ec);
    }
    [[nodiscard]] const std::filesystem::path& Path() const { return m_dir; }

private:
    std::filesystem::path m_dir;
};

// Generates a real synthetic test image (PNG, JPEG, or BMP) using Windows WIC
bool GenerateTestImage(const std::filesystem::path& outPath, GUID containerFormat, UINT w, UINT h, uint8_t r, uint8_t g, uint8_t b) {
    wil::com_ptr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        return false;
    }
    wil::com_ptr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(outPath.c_str(), GENERIC_WRITE))) {
        return false;
    }
    wil::com_ptr<IWICBitmapEncoder> enc;
    if (FAILED(wic->CreateEncoder(containerFormat, nullptr, &enc)) ||
        FAILED(enc->Initialize(stream.get(), WICBitmapEncoderNoCache))) {
        return false;
    }
    wil::com_ptr<IWICBitmapFrameEncode> frame;
    wil::com_ptr<IPropertyBag2> props;
    if (FAILED(enc->CreateNewFrame(&frame, &props)) || FAILED(frame->Initialize(props.get()))) {
        return false;
    }
    if (FAILED(frame->SetSize(w, h))) {
        return false;
    }
    WICPixelFormatGUID pf = GUID_WICPixelFormat24bppBGR;
    (void)frame->SetPixelFormat(&pf);

    const UINT stride = w * 3u;
    std::vector<uint8_t> row(stride);
    for (UINT x = 0; x < w; ++x) {
        row[x * 3 + 0] = static_cast<uint8_t>((b + x / 16) & 0xFFu);
        row[x * 3 + 1] = g;
        row[x * 3 + 2] = r;
    }
    for (UINT y = 0; y < h; ++y) {
        if (FAILED(frame->WritePixels(1, stride, stride, row.data()))) {
            return false;
        }
    }
    return SUCCEEDED(frame->Commit()) && SUCCEEDED(enc->Commit());
}

std::string WideToUtf8(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

}  // namespace

TEST(WallpaperThemeM4Test, Composes4K6AreaWallpaperWithCacheHitAndActiveLockProtection) {
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    auto uninitCom = wil::scope_exit([&] {
        if (SUCCEEDED(comHr)) {
            CoUninitialize();
        }
    });

    ScopedTempDir tmp;
    // Generate 4K JPEG (3840x2160), 1080p PNG, and BMP test images
    const auto imgJpg4k = tmp.Path() / L"src_4k.jpg";
    const auto imgPng = tmp.Path() / L"src_2.png";
    const auto imgBmp = tmp.Path() / L"src_3.bmp";
    ASSERT_TRUE(GenerateTestImage(imgJpg4k, GUID_ContainerFormatJpeg, 3840, 2160, 40, 120, 220));
    ASSERT_TRUE(GenerateTestImage(imgPng, GUID_ContainerFormatPng, 1280, 720, 200, 90, 60));
    ASSERT_TRUE(GenerateTestImage(imgBmp, GUID_ContainerFormatBmp, 800, 600, 60, 180, 110));

    deskmaster::db::Database db(tmp.Path() / L"deskmaster.db");
    ASSERT_TRUE(db.Open().ok);

    // Build 4K 6-area canvas with Gutter, CornerRadius, DimOverlay & Taskbar WorkArea respect
    deskmaster::wallpaper::WallpaperCanvasSpec spec{};
    spec.monitorId = "mon-test-1";
    spec.widthPx = 3840;
    spec.heightPx = 2160;
    spec.workAreaLocalPx = {0, 0, 3840, 2088};
    spec.respectTaskbarWorkArea = true;
    spec.gutterPx = 16.0f;
    spec.areaCornerRadiusPx = 18.0f;
    spec.areas = deskmaster::wallpaper::CreateWallpaperTemplateAreas("6-grid");
    ASSERT_EQ(spec.areas.size(), 6u);
    spec.areas[0].imagePath = imgJpg4k.wstring();
    spec.areas[0].fitMode = deskmaster::wallpaper::FitMode::Fill;
    spec.areas[0].dimOverlayArgb = 0x33000000u;
    spec.areas[1].imagePath = imgPng.wstring();
    spec.areas[1].fitMode = deskmaster::wallpaper::FitMode::Fit;
    spec.areas[2].imagePath = imgBmp.wstring();
    spec.areas[2].fitMode = deskmaster::wallpaper::FitMode::Stretch;
    spec.areas[3].imagePath = imgBmp.wstring();
    spec.areas[3].fitMode = deskmaster::wallpaper::FitMode::Tile;

    const auto cacheDir = tmp.Path() / L"cache";
    const auto r1 = deskmaster::wallpaper::ComposeOrGetCachedWallpaper(spec, cacheDir, &db);
    ASSERT_TRUE(r1.ok) << r1.errorMessage;
    EXPECT_FALSE(r1.cacheHit);
    EXPECT_TRUE(std::filesystem::exists(r1.outputPath));
    EXPECT_GT(r1.fileBytes, 1024);

    // Second call with identical spec must hit cache immediately (FR-107)
    const auto r2 = deskmaster::wallpaper::ComposeOrGetCachedWallpaper(spec, cacheDir, &db);
    ASSERT_TRUE(r2.ok);
    EXPECT_TRUE(r2.cacheHit);
    EXPECT_EQ(r2.outputPath, r1.outputPath);

    // Produce a second composed wallpaper & mark it active (is_active_lock=1);
    // clearing inactive cache MUST remove r1 while strictly protecting r3! (FR-106)
    spec.gutterPx = 24.0f;
    const auto r3 = deskmaster::wallpaper::ComposeOrGetCachedWallpaper(spec, cacheDir, &db);
    ASSERT_TRUE(r3.ok);
    ASSERT_NE(r3.cacheKey, r1.cacheKey);
    ASSERT_TRUE(db.MarkActiveWallpaperForMonitor(spec.monitorId, r3.cacheKey));

    const int32_t removed = db.PruneInactiveWallpaperCache(0, true);
    EXPECT_EQ(removed, 1);
    EXPECT_FALSE(std::filesystem::exists(r1.outputPath));  // Old inactive removed
    EXPECT_TRUE(std::filesystem::exists(r3.outputPath));   // Currently active strictly preserved!

    // Verify FR-094 Precomputed Static Gaussian Blur Tile from the 4K composed wallpaper
    const auto blurTile = deskmaster::theme::ComputeStaticBlurredBackdropTile(
        r3.outputPath, 3840, 2160, 100, 100, 480, 420, 14, 0xC41C1E26u, 0.62f);
    EXPECT_EQ(blurTile.width, 240u);
    EXPECT_EQ(blurTile.height, 210u);
    EXPECT_EQ(blurTile.bgraPremultiplied.size(), 240u * 210u * 4u);

    // Verify C ABI preview renderer for C# WinUI 3 Wallpaper Editor
    const auto previewPng = tmp.Path() / L"ui_preview.png";
    const std::string jsonSpec =
        R"({"monitorId":"m1","widthPx":640,"heightPx":360,"gutterPx":8,"areaCornerRadiusPx":10,"areas":[{"areaId":"a1","x":0,"y":0,"w":0.5,"h":1,"fitMode":"fill","dimOverlayArgb":"#22000000"},{"areaId":"a2","x":0.5,"y":0,"w":0.5,"h":1,"fitMode":"fit"}]})";
    EXPECT_EQ(dm_wallpaper_render_preview_json(jsonSpec.c_str(), WideToUtf8(previewPng.wstring()).c_str()), DM_OK);
    EXPECT_TRUE(std::filesystem::exists(previewPng));
}
