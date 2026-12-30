#pragma once

#include <stdint.h>

#ifdef _WIN32
#  ifdef DESKMASTER_ENGINE_EXPORTS
#    define DM_ENGINE_API __declspec(dllexport)
#  else
#    define DM_ENGINE_API __declspec(dllimport)
#  endif
#else
#  define DM_ENGINE_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum dm_status_t {
    DM_OK = 0,
    DM_ERR_INVALID_ARG = -1,
    DM_ERR_BUFFER_TOO_SMALL = -2,
    DM_ERR_INTERNAL = -3
} dm_status_t;

/* Returns monotonic C ABI contract version. */
DM_ENGINE_API uint32_t dm_engine_get_api_version(void);

/* Copies null-terminated UTF-8 engine version string (e.g. "1.0.0"). */
DM_ENGINE_API int32_t dm_engine_get_version_string(char* buffer, uint32_t buffer_size);

/* Copies thread-local UTF-8 diagnostic message from the last failed call. */
DM_ENGINE_API int32_t dm_engine_get_last_error(char* buffer, uint32_t buffer_size);

/* Runs lightweight in-memory self-check (SQLite3 + JSON + WIL). */
DM_ENGINE_API int32_t dm_engine_self_check(char* summary_buffer, uint32_t summary_buffer_size);

/* Renders an offline wallpaper preview PNG directly from a JSON WallpaperCanvasSpec (for C# UI editor). */
DM_ENGINE_API int32_t dm_wallpaper_render_preview_json(const char* spec_json_utf8, const char* output_png_utf8);

#ifdef __cplusplus
}
#endif
