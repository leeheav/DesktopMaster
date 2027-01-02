using System.Runtime.InteropServices;
using WinRT.Interop;

namespace DeskMasterUI;

public sealed partial class MainWindow
{
    // Wire order matches CoreAppState::LaunchOrFocusSettingsUi.
    private static readonly string[] Pages =
        { "home", "organize", "archive", "history", "themes", "wallpaper", "backup" };
    private uint _activationMessage;
    private WindowProc? _windowProc;

    internal void EnableTrayActivation(nint owner)
    {
        nint hwnd = WindowNative.GetWindowHandle(this);
        _activationMessage = RegisterWindowMessageW("DeskMaster.Settings.Activate.v1");
        if (_activationMessage == 0) return;
        _windowProc = OnWindowMessage;
        if (SetWindowSubclass(hwnd, _windowProc, 1, 0))
            Closed += (_, _) => RemoveWindowSubclass(hwnd, _windowProc, 1);
        // Let Core focus this window even if only the normal WinUI handler is available.
        PostMessageW(owner, _activationMessage, 0, hwnd);
    }

    private nint OnWindowMessage(nint hwnd, uint msg, nuint page, nint data, nuint id, nuint reference)
    {
        if (msg != _activationMessage) return DefSubclassProc(hwnd, msg, page, data);
        if (data == 0 && page < (nuint)Pages.Length)
        {
            // Dispatch navigation outside the native callback.
            DispatcherQueue.TryEnqueue(() =>
            {
                if (Content is MainWindowContent view) view.SelectNavItem(Pages[page]);
            });
        }
        return 0;
    }

    private delegate nint WindowProc(nint hwnd, uint msg, nuint page, nint data, nuint id, nuint reference);

    [DllImport("user32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
    private static extern uint RegisterWindowMessageW(string name);
    [DllImport("user32.dll", ExactSpelling = true)]
    private static extern bool PostMessageW(nint hwnd, uint msg, nuint wParam, nint lParam);
    [DllImport("comctl32.dll", ExactSpelling = true)]
    private static extern bool SetWindowSubclass(nint hwnd, WindowProc proc, nuint id, nuint reference);
    [DllImport("comctl32.dll", ExactSpelling = true)]
    private static extern bool RemoveWindowSubclass(nint hwnd, WindowProc proc, nuint id);
    [DllImport("comctl32.dll", ExactSpelling = true)]
    private static extern nint DefSubclassProc(nint hwnd, uint msg, nuint wParam, nint lParam);
}
