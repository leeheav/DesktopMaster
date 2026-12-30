#include "deskmaster/engine_capi.h"
#include "deskmaster/engine_version.h"
#include "deskmaster/wallpaper_composer.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <exception>
#include <string>
#include <string_view>

namespace {

thread_local std::string g_lastError;

void SetLastErrorMessage(std::string message) {
    g_lastError = std::move(message);
}

int32_t CopyUtf8ToBuffer(std::string_view text, char* buffer, uint32_t bufferSize) {
    if (buffer == nullptr || bufferSize == 0) {
        SetLastErrorMessage("Output buffer is null or empty.");
        return DM_ERR_INVALID_ARG;
    }
    if (text.size() + 1 > static_cast<size_t>(bufferSize)) {
        SetLastErrorMessage("Output buffer too small.");
        return DM_ERR_BUFFER_TOO_SMALL;
    }
    std::memcpy(buffer, text.data(), text.size());
    buffer[text.size()] = '\0';
    return DM_OK;
}

}  // namespace

extern "C" {

uint32_t dm_engine_get_api_version(void) {
    return deskmaster::engine::kApiVersion;
}

int32_t dm_engine_get_version_string(char* buffer, uint32_t buffer_size) {
    const auto info = deskmaster::engine::GetVersionInfo();
    return CopyUtf8ToBuffer(info.versionString, buffer, buffer_size);
}

int32_t dm_engine_get_last_error(char* buffer, uint32_t buffer_size) {
    if (buffer == nullptr || buffer_size == 0) {
        return DM_ERR_INVALID_ARG;
    }
    const size_t copyLen = std::min(g_lastError.size(), static_cast<size_t>(buffer_size - 1));
    if (copyLen > 0) {
        std::memcpy(buffer, g_lastError.data(), copyLen);
    }
    buffer[copyLen] = '\0';
    return DM_OK;
}

int32_t dm_engine_self_check(char* summary_buffer, uint32_t summary_buffer_size) {
    try {
        const std::string summary = deskmaster::engine::RunSelfCheckDiagnostics();
        return CopyUtf8ToBuffer(summary, summary_buffer, summary_buffer_size);
    } catch (const std::exception& ex) {
        SetLastErrorMessage(ex.what());
        return DM_ERR_INTERNAL;
    } catch (...) {
        SetLastErrorMessage("Unknown internal error during engine self-check.");
        return DM_ERR_INTERNAL;
    }
}

int32_t dm_wallpaper_render_preview_json(const char* spec_json_utf8, const char* output_png_utf8) {
    if (spec_json_utf8 == nullptr || output_png_utf8 == nullptr) {
        SetLastErrorMessage("Null spec_json_utf8 or output_png_utf8.");
        return DM_ERR_INVALID_ARG;
    }
    try {
        deskmaster::wallpaper::WallpaperCanvasSpec spec{};
        if (!deskmaster::wallpaper::ParseCanvasSpecFromJson(spec_json_utf8, spec)) {
            SetLastErrorMessage("Invalid wallpaper canvas JSON specification.");
            return DM_ERR_INVALID_ARG;
        }
        const int wlen = MultiByteToWideChar(CP_UTF8, 0, output_png_utf8, -1, nullptr, 0);
        if (wlen <= 1) {
            SetLastErrorMessage("Invalid output PNG path.");
            return DM_ERR_INVALID_ARG;
        }
        std::wstring outW(static_cast<size_t>(wlen - 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, output_png_utf8, -1, outW.data(), wlen - 1);

        const auto res = deskmaster::wallpaper::ComposeStaticWallpaper(spec, std::filesystem::path(outW));
        if (!res.ok) {
            SetLastErrorMessage(res.errorMessage);
            return DM_ERR_INTERNAL;
        }
        return DM_OK;
    } catch (const std::exception& ex) {
        SetLastErrorMessage(ex.what());
        return DM_ERR_INTERNAL;
    } catch (...) {
        SetLastErrorMessage("Unknown internal error during wallpaper preview rendering.");
        return DM_ERR_INTERNAL;
    }
}

}  // extern "C"
