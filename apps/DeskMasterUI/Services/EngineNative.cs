using System;
using System.Runtime.InteropServices;
using System.Text;

namespace DeskMasterUI.Services;

internal static class EngineNative
{
    private const string DllName = "DeskMasterEngine.dll";

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern uint dm_engine_get_api_version();

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern int dm_engine_get_version_string(byte[] buffer, uint bufferSize);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern int dm_engine_get_last_error(byte[] buffer, uint bufferSize);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern int dm_engine_self_check(byte[] summaryBuffer, uint summaryBufferSize);

    [DllImport(DllName, CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern int dm_wallpaper_render_preview_json(byte[] specJsonUtf8, byte[] outputPngUtf8);

    public static uint GetApiVersion() => dm_engine_get_api_version();

    public static string GetVersionString()
    {
        var buffer = new byte[64];
        int rc = dm_engine_get_version_string(buffer, (uint)buffer.Length);
        if (rc != 0)
        {
            throw new InvalidOperationException($"dm_engine_get_version_string failed ({rc}): {GetLastError()}");
        }
        return DecodeUtf8NullTerminated(buffer);
    }

    public static string RunSelfCheck()
    {
        var buffer = new byte[1024];
        int rc = dm_engine_self_check(buffer, (uint)buffer.Length);
        if (rc != 0)
        {
            throw new InvalidOperationException($"dm_engine_self_check failed ({rc}): {GetLastError()}");
        }
        return DecodeUtf8NullTerminated(buffer);
    }

    public static void RenderWallpaperPreview(string specJson, string outputPngPath)
    {
        byte[] specBytes = Encoding.UTF8.GetBytes(specJson + '\0');
        byte[] outBytes = Encoding.UTF8.GetBytes(outputPngPath + '\0');
        int rc = dm_wallpaper_render_preview_json(specBytes, outBytes);
        if (rc != 0)
        {
            throw new InvalidOperationException($"dm_wallpaper_render_preview_json failed ({rc}): {GetLastError()}");
        }
    }

    public static string GetLastError()
    {
        var buffer = new byte[512];
        int rc = dm_engine_get_last_error(buffer, (uint)buffer.Length);
        return rc == 0 ? DecodeUtf8NullTerminated(buffer) : $"Error code {rc}";
    }

    private static string DecodeUtf8NullTerminated(byte[] buffer)
    {
        int len = Array.IndexOf(buffer, (byte)0);
        if (len < 0)
        {
            len = buffer.Length;
        }
        return Encoding.UTF8.GetString(buffer, 0, len);
    }
}
