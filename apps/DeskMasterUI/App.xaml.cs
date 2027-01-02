using Microsoft.UI.Xaml;
using System;
using System.IO;
using System.Threading.Tasks;

namespace DeskMasterUI;

public partial class App : Application
{
    private Window? _mainWindow;

    public App()
    {
        InitializeComponent();
    }

    protected override void OnLaunched(LaunchActivatedEventArgs args)
    {
        string[] cliArgs = Environment.GetCommandLineArgs();
        int autoCloseMs = ParseIntArg(cliArgs, "--auto-close-ms=");
        string? smokeReportPath = ParseStringArg(cliArgs, "--smoke-report=");
        string? pipeName = ParseStringArg(cliArgs, "--pipe=");
        string route = ParseStringArg(cliArgs, "--route=") ?? "home";

        if (!string.IsNullOrWhiteSpace(smokeReportPath))
        {
            string? dir = Path.GetDirectoryName(smokeReportPath);
            if (!string.IsNullOrEmpty(dir))
            {
                Directory.CreateDirectory(dir);
            }
        }

        var mainWindow = new MainWindow(pipeName, route, smokeReportPath);
        _mainWindow = mainWindow;
        _mainWindow.Closed += (_, _) =>
        {
            // Enforce complete process termination on window close (0 MB residual memory).
            _mainWindow = null;
            Exit();
            Environment.Exit(0);
        };
        _mainWindow.Activate();
        if (nint.TryParse(ParseStringArg(cliArgs, "--notify-hwnd="), out var owner) && owner > 0)
            mainWindow.EnableTrayActivation(owner);

        if (autoCloseMs > 0)
        {
            _ = AutoCloseAsync(mainWindow, autoCloseMs);
        }
    }

    private static async Task AutoCloseAsync(Window window, int delayMs)
    {
        await Task.Delay(delayMs);
        window.DispatcherQueue.TryEnqueue(window.Close);
    }

    private static int ParseIntArg(string[] args, string prefix)
    {
        foreach (string arg in args)
        {
            if (arg.StartsWith(prefix, StringComparison.OrdinalIgnoreCase) &&
                int.TryParse(arg.AsSpan(prefix.Length), out int val) &&
                val > 0)
            {
                return val;
            }
        }
        return 0;
    }

    private static string? ParseStringArg(string[] args, string prefix)
    {
        foreach (string arg in args)
        {
            if (arg.StartsWith(prefix, StringComparison.OrdinalIgnoreCase))
            {
                string val = arg[prefix.Length..].Trim('"');
                if (!string.IsNullOrWhiteSpace(val))
                {
                    return val;
                }
            }
        }
        return null;
    }
}
