using CommunityToolkit.Mvvm.ComponentModel;
using DeskMasterUI.Services;
using Microsoft.UI.Composition.SystemBackdrops;
using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using Microsoft.UI.Xaml.Media;
using Microsoft.UI.Xaml.Media.Imaging;
using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.IO;
using System.Linq;
using System.Text.Json;
using System.Threading.Tasks;
using Windows.Graphics;
using Windows.Storage.Pickers;
using WinRT.Interop;

namespace DeskMasterUI;

public sealed record DesktopCardRow
{
    public string GroupId { get; init; } = string.Empty;
    public string CardType { get; init; } = "virtual";
    public int ItemCount { get; init; }
    public string ToolId { get; init; } = "";
    public bool Locked { get; init; }
    public double WidthRatio { get; init; }
    public double HeightRatio { get; init; }

    public string Title { get; init; } = "";
    public string IconGlyph => CardType switch { "portal" => "\uE8B7", "tool" => "\uE90F", _ => "\uE8A9" };
    public SolidColorBrush IconBrush => new(CardType switch
    {
        "portal" => Windows.UI.Color.FromArgb(255, 255, 209, 139),
        "tool" => Windows.UI.Color.FromArgb(255, 188, 165, 255),
        _ => Windows.UI.Color.FromArgb(255, 136, 201, 255)
    });
    public string MetaBadge => CardType switch
    {
        "portal" => $"文件夹卡片 · {ItemCount} 项",
        "tool" => "工具卡片",
        _ => $"分组卡片 · {ItemCount} 项"
    };
}

public sealed class VirtualPreviewRow
{
    public string DisplayName { get; init; } = string.Empty;
    public string TargetArrow { get; init; } = string.Empty;
    public string MatchedRuleName { get; init; } = string.Empty;
}

public sealed partial class PhysicalPreviewRow : ObservableObject
{
    public long OpId { get; init; }
    public string DisplayName { get; init; } = string.Empty;
    public string TargetSummary { get; init; } = string.Empty;
    public bool IsExecutable { get; init; }

    [ObservableProperty]
    private bool _included;
}

public sealed class BatchHistoryRow
{
    public string BatchId { get; init; } = string.Empty;
    public string SummaryLine { get; init; } = string.Empty;
}

public sealed class UndoPreviewRow
{
    public long OpId { get; init; }
    public string StatusLabel { get; init; } = string.Empty;
    public string PathDetail { get; init; } = string.Empty;
}

public sealed partial class WallpaperAreaItem : ObservableObject
{
    public string AreaId { get; init; } = "area-1";
    public float X { get; set; }
    public float Y { get; set; }
    public float W { get; set; } = 1.0f;
    public float H { get; set; } = 1.0f;
    public string FitMode { get; set; } = "fill";
    public int DimPercent { get; set; } = 15;

    [ObservableProperty]
    private string _label = string.Empty;

    [ObservableProperty]
    private string _imagePath = string.Empty;

    public string ImageDisplay => string.IsNullOrEmpty(ImagePath) ? "点击「选择图片」设置区块图片" : Path.GetFileName(ImagePath);

    partial void OnImagePathChanged(string value) => OnPropertyChanged(nameof(ImageDisplay));
}

public sealed partial class MainViewModel : ObservableObject
{
    private static readonly Dictionary<string, string> ThemeDisplayNames = new(StringComparer.OrdinalIgnoreCase)
    {
        ["theme-ios-liquid-glass"] = "iOS 液态玻璃",
        ["theme-minimal-clean"] = "极简浅白",
        ["theme-european-classic"] = "欧式典雅",
        ["theme-cartoon-pop"] = "糖果卡通",
        ["theme-cyber-neon"] = "赛博霓虹",
        ["theme-nordic-sage"] = "森系柔和",
    };

    [ObservableProperty]
    private string _homeSummaryLine = "正在连接桌面大师主程序，读取你的桌面卡片...";

    [ObservableProperty]
    private string _activeThemeBadge = "当前主题：iOS 液态玻璃";

    [ObservableProperty]
    private string _liveStatusBadge = "桌面守护运行中";

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(CardMessageVisibility))]
    private string _cardActionMessage = string.Empty;
    public Visibility CardMessageVisibility => string.IsNullOrEmpty(CardActionMessage) ? Visibility.Collapsed : Visibility.Visible;

    [ObservableProperty]
    [NotifyPropertyChangedFor(nameof(OrganizeMessageVisibility))]
    private string _organizeStatusMessage = string.Empty;
    public Visibility OrganizeMessageVisibility => string.IsNullOrEmpty(OrganizeStatusMessage) ? Visibility.Collapsed : Visibility.Visible;

    [ObservableProperty]
    private string _archiveStatusMessage = string.Empty;

    [ObservableProperty]
    private string _historyStatusMessage = "选择归档记录，预览并还原文件。";

    [ObservableProperty]
    private string _wallpaperStatusMessage = "选择布局模板，为每个区块选择图片，然后点击「应用壁纸」。";

    [ObservableProperty]
    private string _settingsStatusMessage = "选择主题即可应用。切换场景或调整背景模糊和圆角，请使用下方设置。";

    public ObservableCollection<DesktopCardRow> DesktopCards { get; } = new();
    public ObservableCollection<VirtualPreviewRow> VirtualPreviewItems { get; } = new();
    public ObservableCollection<PhysicalPreviewRow> PhysicalPreviewItems { get; } = new();
    public ObservableCollection<BatchHistoryRow> HistoryBatches { get; } = new();
    public ObservableCollection<UndoPreviewRow> UndoPreviewItems { get; } = new();
    public ObservableCollection<WallpaperAreaItem> WallpaperAreas { get; } = new();

    public string LastVirtualSnapshotId { get; set; } = string.Empty;
    public string PendingPhysicalBatchId { get; set; } = string.Empty;
    public string PendingPhysicalConfirmToken { get; set; } = string.Empty;
    public string PendingUndoBatchId { get; set; } = string.Empty;
    public string PendingUndoConfirmToken { get; set; } = string.Empty;
    public string ActiveMonitorId { get; set; } = "default-primary";
    public int ActiveMonitorWidth { get; set; } = 1920;
    public int ActiveMonitorHeight { get; set; } = 1080;
    public bool StaticBlurEnabled { get; private set; } = true;
    public int StaticBlurRadius { get; private set; } = 14;
    public double CornerRadius { get; private set; } = 22;
    public string SelectedThemeId { get; set; } = "theme-ios-liquid-glass";

    public static string GetFriendlyThemeName(string themeId)
    {
        return ThemeDisplayNames.TryGetValue(themeId, out string? name) ? name : themeId;
    }

    // Keep pipe I/O and JSON decoding independent of the window's dispatcher.
    // The first request can run while WinUI is building the navigation shell.
    internal sealed record Snapshot(string State, List<DesktopCardRow>? Cards);

    internal static async Task<Snapshot> ReadSnapshotAsync(string pipeName, bool includeCards)
    {
        var client = new IpcPipeClient(pipeName);
        string state = await client.SendRequestAsync("""{"method":"core.getRuntimeState"}""").ConfigureAwait(false);
        var cards = includeCards ? await ReadCardsAsync(client).ConfigureAwait(false) : null;
        return new Snapshot(state, cards);
    }

    internal void ApplySnapshot(Snapshot snapshot)
    {
        using var stateDoc = JsonDocument.Parse(snapshot.State);
        var root = stateDoc.RootElement;
        int groupCount = root.GetProperty("groupCount").GetInt32();
        int itemCount = root.GetProperty("itemCount").GetInt32();
        SelectedThemeId = root.GetProperty("activeThemeId").GetString() ?? "theme-ios-liquid-glass";
        bool fencesVis = root.GetProperty("fencesVisible").GetBoolean();
        if (root.TryGetProperty("staticBlurEnabled", out var blur)) StaticBlurEnabled = blur.GetBoolean();
        if (root.TryGetProperty("staticBlurRadiusPx", out var radius)) StaticBlurRadius = radius.GetInt32();
        if (root.TryGetProperty("groupCornerRadiusDip", out var corner)) CornerRadius = corner.GetDouble();
        string theme = GetFriendlyThemeName(SelectedThemeId);
        ActiveThemeBadge = $"当前主题：{theme}";
        LiveStatusBadge = fencesVis ? "桌面卡片已显示" : "桌面卡片已隐藏";
        HomeSummaryLine = $"共 {groupCount} 张卡片  ·  {itemCount} 个图标与文件  ·  {theme}";
        if (snapshot.Cards != null) ApplyCards(snapshot.Cards);
    }

    private void ApplyCards(List<DesktopCardRow> cards)
    {
        // Preserve existing controls when refreshing the same desktop.
        for (int i = 0; i < cards.Count; i++)
        {
            if (i >= DesktopCards.Count) DesktopCards.Add(cards[i]);
            else if (DesktopCards[i] != cards[i]) DesktopCards[i] = cards[i];
        }
        while (DesktopCards.Count > cards.Count) DesktopCards.RemoveAt(DesktopCards.Count - 1);
    }

    public async Task RefreshCardsListAsync(string? pipeName)
    {
        if (!string.IsNullOrWhiteSpace(pipeName))
            ApplyCards(await ReadCardsAsync(new IpcPipeClient(pipeName)));
    }

    private static async Task<List<DesktopCardRow>> ReadCardsAsync(IpcPipeClient client)
    {
        string resp = await client.SendRequestAsync("""{"method":"group.list"}""", requestId: 3).ConfigureAwait(false);
        using var doc = JsonDocument.Parse(resp);
        var groupsEl = doc.RootElement.GetProperty("groups");
        var cards = new List<DesktopCardRow>(groupsEl.GetArrayLength());
        foreach (var g in groupsEl.EnumerateArray())
        {
            cards.Add(new DesktopCardRow
            {
                GroupId = g.GetProperty("id").GetString() ?? "",
                Title = g.GetProperty("title").GetString() ?? "",
                CardType = g.GetProperty("type").GetString() ?? "virtual",
                ItemCount = g.GetProperty("itemCount").GetInt32(),
                ToolId = g.TryGetProperty("toolId", out var tool) ? tool.GetString() ?? "" : "",
                Locked = g.GetProperty("locked").GetBoolean(),
                WidthRatio = g.TryGetProperty("width", out var w) ? w.GetDouble() : 0.24,
                HeightRatio = g.TryGetProperty("height", out var h) ? h.GetDouble() : 0.40,
            });
        }
        return cards;
    }
}

public sealed partial class MainWindow : Window
{
    [System.Runtime.InteropServices.DllImport("user32.dll")]
    private static extern uint GetDpiForWindow(IntPtr hwnd);

    public MainWindow(string? pipeName = null, string initialRoute = "home", string? smokeReportPath = null)
    {
        Title = "桌面大师";
        var view = new MainWindowContent(this, pipeName, initialRoute, smokeReportPath);
        Content = view;
        if (DesktopAcrylicController.IsSupported())
        {
            SystemBackdrop = new DesktopAcrylicBackdrop();
        }
        else if (MicaController.IsSupported())
        {
            SystemBackdrop = new MicaBackdrop();
        }

        ExtendsContentIntoTitleBar = true;
        SetTitleBar(view.TitleBar);
        var area = Microsoft.UI.Windowing.DisplayArea.GetFromWindowId(
            AppWindow.Id, Microsoft.UI.Windowing.DisplayAreaFallback.Primary).WorkArea;
        double scale = GetDpiForWindow(WindowNative.GetWindowHandle(this)) / 96.0;
        int width = Math.Min((int)(1100 * scale), (int)(area.Width * 0.94));
        int height = Math.Min((int)(760 * scale), (int)(area.Height * 0.94));
        AppWindow.MoveAndResize(new RectInt32(area.X + (area.Width - width) / 2,
            area.Y + (area.Height - height) / 2, width, height));
    }
}

// UserControl owns the XAML namescope required for resolving deferred panels.
public sealed partial class MainWindowContent : UserControl
{
    private readonly Window _window;
    private readonly string? _pipeName;
    public MainViewModel ViewModel { get; } = new();
    internal UIElement TitleBar => AppTitleBar;

    internal MainWindowContent(Window window, string? pipeName, string initialRoute, string? smokeReportPath)
    {
        _window = window;
        _pipeName = pipeName;
        _smokeReportPath = smokeReportPath;
        string normalized = NormalizeRoute(initialRoute);
        if (!string.IsNullOrWhiteSpace(pipeName) && normalized is "home" or "themes")
        {
            _initialSnapshot = Task.Run(() => MainViewModel.ReadSnapshotAsync(pipeName, normalized == "home"));
        }
        InitializeComponent();
        // SelectionChanged may fire synchronously or after activation. Only one
        // navigation owns the initial refresh and any optional diagnostics.
        SelectNavItem(normalized);
        Navigate(normalized);
    }

    private FrameworkElement? _activePanel;
    private Task<MainViewModel.Snapshot>? _initialSnapshot;
    private string? _smokeReportPath;
    private int _refreshVersion;

    private async Task RefreshHomeAsync(bool includeCards = true)
    {
        int version = ++_refreshVersion;
        var initial = _initialSnapshot;
        _initialSnapshot = null;
        var report = _smokeReportPath;
        _smokeReportPath = null;
        string? state = null;
        try
        {
            if (!string.IsNullOrWhiteSpace(_pipeName))
            {
                var snapshot = await (initial ?? MainViewModel.ReadSnapshotAsync(_pipeName, includeCards));
                state = snapshot.State;
                if (version == _refreshVersion)
                {
                    ViewModel.ApplySnapshot(snapshot);
                    if (ThemesPanel != null)
                    {
                        StaticBlurSwitch.IsOn = ViewModel.StaticBlurEnabled;
                        BlurRadiusSlider.Value = ViewModel.StaticBlurRadius;
                        ThemeCornerSlider.Value = ViewModel.CornerRadius;
                    }
                }
            }
            else
            {
                ViewModel.LiveStatusBadge = "独立预览模式";
                ViewModel.HomeSummaryLine = "请先启动桌面大师主程序，再从托盘打开设置。";
            }
        }
        catch (Exception)
        {
            if (version == _refreshVersion)
            {
                ViewModel.LiveStatusBadge = "未连接到主程序";
                ViewModel.HomeSummaryLine = "无法读取桌面。请检查主程序后刷新。";
            }
        }
        UpdateEmptyStateHints();
        if (report != null) await Task.Run(() => WriteSmokeReport(report, state));
    }

    // Only explicit smoke tests load the diagnostic DLL at startup.
    private static void WriteSmokeReport(string path, string? state)
    {
        JsonElement? engine = null;
        try
        {
            _ = EngineNative.GetApiVersion();
            _ = EngineNative.GetVersionString();
            engine = JsonSerializer.Deserialize<JsonElement>(EngineNative.RunSelfCheck());
        }
        catch (Exception) { /* A null diagnostic result signals failure to the harness. */ }
        var report = new
        {
            engine,
            coreRuntime = state == null ? (JsonElement?)null : JsonSerializer.Deserialize<JsonElement>(state)
        };
        File.WriteAllText(path, JsonSerializer.Serialize(report));
    }

    private static string NormalizeRoute(string route)
    {
        return route.ToLowerInvariant() switch
        {
            "organize" => "organize",
            "archive" => "archive",
            "themes" or "settings" => "themes",
            "wallpaper" => "wallpaper",
            "history" => "history",
            "backup" => "backup",
            _ => "home",
        };
    }

    internal void SelectNavItem(string normalizedRoute)
    {
        NavView.SelectedItem = normalizedRoute switch
        {
            "organize" => NavOrganize,
            "archive" => NavArchive,
            "themes" => NavThemes,
            "wallpaper" => NavWallpaper,
            "history" => NavHistory,
            "backup" => NavBackup,
            _ => NavHome,
        };
    }

    private void Navigate(string route)
    {
        string name = route switch
        {
            "organize" => nameof(OrganizePanel),
            "archive" => nameof(ArchivePanel),
            "history" => nameof(HistoryPanel),
            "themes" => nameof(ThemesPanel),
            "wallpaper" => nameof(WallpaperPanel),
            "backup" => nameof(BackupPanel),
            _ => nameof(HomePanel)
        };
        if (_activePanel?.Name == name) return;
        if (WallpaperPanel != null && _activePanel == WallpaperPanel)
            WallpaperPreviewImage.Source = null;
        if (_activePanel != null) _activePanel.Visibility = Visibility.Collapsed;
        // FindName realizes only the requested x:Load subtree. Keep editor
        // controls on subsequent visits so unfinished changes are preserved.
        _activePanel = (FrameworkElement)FindName(name);
        _activePanel.Visibility = Visibility.Visible;
        UpdateEmptyStateHints();

        switch (route)
        {
            case "home": _ = RefreshHomeAsync(); return;
            case "themes": _ = RefreshHomeAsync(includeCards: false); return;
            case "history": _ = LoadHistoryAsync(); break;
            case "backup": _ = RefreshBackupStatusAsync(); break;
            case "wallpaper": _ = OpenWallpaperAsync(); break;
        }
        if (_smokeReportPath != null) _ = RefreshHomeAsync(includeCards: false);
    }

    private void UpdateEmptyStateHints()
    {
        static void ShowIfEmpty(TextBlock? hint, int count)
        {
            if (hint != null) hint.Visibility = count == 0 ? Visibility.Visible : Visibility.Collapsed;
        }
        ShowIfEmpty(CardsEmptyHint, ViewModel.DesktopCards.Count);
        ShowIfEmpty(VirtualPreviewEmptyHint, ViewModel.VirtualPreviewItems.Count);
        ShowIfEmpty(PhysicalPreviewEmptyHint, ViewModel.PhysicalPreviewItems.Count);
        ShowIfEmpty(HistoryEmptyHint, ViewModel.HistoryBatches.Count);
        ShowIfEmpty(UndoPreviewEmptyHint, ViewModel.UndoPreviewItems.Count);
    }

    private void OnNavSelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        if (args.SelectedItem is NavigationViewItem { Tag: string tag }) Navigate(NormalizeRoute(tag));
    }

    private async Task OpenWallpaperAsync()
    {
        if (ViewModel.WallpaperAreas.Count == 0) LoadWallpaperTemplate("3-asymmetric");
        try
        {
            if (!string.IsNullOrWhiteSpace(_pipeName))
            {
                using var doc = await SendCoreIpcAsync("""{"method":"wallpaper.getMonitors"}""");
                if (doc != null && doc.RootElement.TryGetProperty("monitors", out var monitors) && monitors.GetArrayLength() > 0)
                {
                    var monitor = monitors[0];
                    ViewModel.ActiveMonitorId = monitor.GetProperty("monitorId").GetString() ?? "default-primary";
                    ViewModel.ActiveMonitorWidth = monitor.GetProperty("widthPx").GetInt32();
                    ViewModel.ActiveMonitorHeight = monitor.GetProperty("heightPx").GetInt32();
                }
            }
        }
        catch (Exception ex) { ViewModel.WallpaperStatusMessage = $"读取显示器失败：{ex.Message}"; }
        if (_activePanel == WallpaperPanel) RenderWallpaperPreviewLocal();
    }

    private async Task<JsonDocument?> SendCoreIpcAsync(string payloadJson)
    {
        if (string.IsNullOrWhiteSpace(_pipeName))
        {
            const string msg = "尚未连接到桌面大师主程序，请从右下角托盘图标打开本界面。";
            ViewModel.CardActionMessage = msg;
            ViewModel.OrganizeStatusMessage = msg;
            ViewModel.ArchiveStatusMessage = msg;
            ViewModel.HistoryStatusMessage = msg;
            ViewModel.WallpaperStatusMessage = msg;
            ViewModel.SettingsStatusMessage = msg;
            return null;
        }
        var client = new IpcPipeClient(_pipeName);
        string resp = await client.SendRequestAsync(payloadJson);
        return JsonDocument.Parse(resp);
    }

    // ---- Home & Card Management Handlers ----

    private void OnRecheckClick(object sender, RoutedEventArgs e) => _ = RefreshHomeAsync();

    private void OnQuickJumpClick(object sender, RoutedEventArgs e)
    {
        if (sender is Button { Tag: string tag }) SelectNavItem(NormalizeRoute(tag));
    }

    private async void OnToggleAllFencesClick(object sender, RoutedEventArgs e)
    {
        try
        {
            using var doc = await SendCoreIpcAsync("""{"method":"desktop.toggleAllFences"}""");
            if (doc is null) return;
            await Task.Delay(120);
            await RefreshHomeAsync();
            ViewModel.CardActionMessage = "已切换全部桌面卡片的显示状态。";
        }
        catch (Exception ex)
        {
            ViewModel.CardActionMessage = $"切换失败：{ex.Message}";
        }
    }

    private async void OnRestoreSystemDesktopClick(object sender, RoutedEventArgs e)
    {
        try
        {
            using var doc = await SendCoreIpcAsync("""{"method":"desktop.restoreSystem"}""");
            if (doc is null) return;
            await RefreshHomeAsync();
            ViewModel.CardActionMessage = "已恢复 Windows 桌面图标。";
        }
        catch (Exception ex)
        {
            ViewModel.CardActionMessage = $"恢复失败：{ex.Message}";
        }
    }

    private async void OnCreateNewCardClick(object sender, RoutedEventArgs e)
    {
        try
        {
            var name = new TextBox { PlaceholderText = "例如：开发工具", MaxLength = 128, Header = "卡片名称" };
            var dialog = CardDialog("添加分组卡片", name, "添加");
            dialog.IsPrimaryButtonEnabled = false;
            name.TextChanged += (_, _) => dialog.IsPrimaryButtonEnabled = !string.IsNullOrWhiteSpace(name.Text);
            if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;
            string title = name.Text.Trim();
            await ApplyCardActionAsync(new { method = "group.createVirtual", title }, $"已添加分组卡片「{title}」。");
        }
        catch (Exception ex)
        {
            ViewModel.CardActionMessage = $"添加分组卡片失败：{ex.Message}";
        }
    }

    private async void OnAddFolderPortalClick(object sender, RoutedEventArgs e)
    {
        try
        {
            var picker = new FolderPicker();
            InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(_window));
            picker.FileTypeFilter.Add("*");
            var folder = await picker.PickSingleFolderAsync();
            if (folder is null) return;

            await ApplyCardActionAsync(new { method = "group.createPortal", title = folder.Name, directory = folder.Path },
                $"已添加文件夹卡片「{folder.Name}」。");
        }
        catch (Exception ex)
        {
            ViewModel.CardActionMessage = $"添加文件夹卡片失败：{ex.Message}";
        }
    }

    private async void OnRenameCardClick(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn || btn.Tag is not string groupId) return;
        DesktopCardRow? card = ViewModel.DesktopCards.FirstOrDefault(c => c.GroupId == groupId);
        if (card is null) return;

        try
        {
            var name = new TextBox { Text = card.Title, MaxLength = 128, Header = "卡片名称" };
            var dialog = CardDialog("重命名卡片", name, "保存");
            dialog.IsPrimaryButtonEnabled = false;
            name.TextChanged += (_, _) => dialog.IsPrimaryButtonEnabled =
                !string.IsNullOrWhiteSpace(name.Text) && name.Text.Trim() != card.Title;
            dialog.Opened += (_, _) => name.SelectAll();
            if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;
            string newTitle = name.Text.Trim();
            await ApplyCardActionAsync(new { method = "group.rename", groupId, newTitle }, $"已重命名为「{newTitle}」。");
        }
        catch (Exception ex) { ViewModel.CardActionMessage = $"重命名失败：{ex.Message}"; }
    }

    private async void OnDeleteCardClick(object sender, RoutedEventArgs e)
    {
        if (sender is not Button { Tag: string groupId }) return;
        var card = ViewModel.DesktopCards.FirstOrDefault(c => c.GroupId == groupId);
        if (card is null) return;
        try
        {
            var message = card.ToolId == "note" ? "移除后，备忘录中的文字也会被删除。" :
                card.CardType == "tool" ? "移除后，工具的当前状态将丢失。" : "仅移除卡片，文件和文件夹会保留在原位置。";
            var dialog = CardDialog($"移除「{card.Title}」？", new TextBlock { Text = message, TextWrapping = TextWrapping.Wrap }, "移除");
            dialog.DefaultButton = ContentDialogButton.Close;
            if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;
            await ApplyCardActionAsync(new { method = "group.delete", groupId }, $"已移除「{card.Title}」。");
        }
        catch (Exception ex) { ViewModel.CardActionMessage = $"移除卡片失败：{ex.Message}"; }
    }

    // ---- Organize & History Handlers ----

    private async void OnPreviewVirtualClick(object sender, RoutedEventArgs e)
    {
        try
        {
            await ViewModel.RefreshCardsListAsync(_pipeName);
            using var doc = await SendCoreIpcAsync("""{"method":"organize.previewVirtual"}""");
            if (doc is null) return;

            var nameLookup = ViewModel.DesktopCards.ToDictionary(c => c.GroupId, c => c.Title);
            ViewModel.VirtualPreviewItems.Clear();
            foreach (var el in doc.RootElement.GetProperty("items").EnumerateArray())
            {
                string toId = el.GetProperty("toGroupId").GetString() ?? "";
                string targetLabel = nameLookup.TryGetValue(toId, out string? friendly) ? friendly : toId;
                ViewModel.VirtualPreviewItems.Add(new VirtualPreviewRow
                {
                    DisplayName = el.GetProperty("displayName").GetString() ?? "",
                    TargetArrow = $"→ {targetLabel}",
                    MatchedRuleName = el.GetProperty("matchedRuleName").GetString() ?? "",
                });
            }
            int changed = doc.RootElement.GetProperty("changedCount").GetInt32();
            ViewModel.OrganizeStatusMessage = $"共 {ViewModel.VirtualPreviewItems.Count} 项，预计调整 {changed} 项。";
            UpdateEmptyStateHints();
        }
        catch (Exception ex)
        {
            ViewModel.OrganizeStatusMessage = $"生成归类预览失败：{ex.Message}";
        }
    }

    private async void OnApplyVirtualClick(object sender, RoutedEventArgs e)
    {
        try
        {
            using var doc = await SendCoreIpcAsync("""{"method":"organize.applyVirtual"}""");
            if (doc is null) return;
            ViewModel.VirtualPreviewItems.Clear();
            ViewModel.LastVirtualSnapshotId = doc.RootElement.GetProperty("snapshotId").GetString() ?? "";
            ViewModel.OrganizeStatusMessage = "已应用自动归类。点击「撤销归类」可恢复上次布局。";
            await RefreshHomeAsync();
        }
        catch (Exception ex)
        {
            ViewModel.OrganizeStatusMessage = $"执行归类失败：{ex.Message}";
        }
    }

    private async void OnUndoVirtualClick(object sender, RoutedEventArgs e)
    {
        try
        {
            string req = JsonSerializer.Serialize(new { method = "organize.undoVirtual", snapshotId = ViewModel.LastVirtualSnapshotId });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;
            bool ok = doc.RootElement.GetProperty("ok").GetBoolean();
            if (ok)
            {
                ViewModel.VirtualPreviewItems.Clear();
                await RefreshHomeAsync();
            }
            ViewModel.OrganizeStatusMessage = ok ? "已撤销上次自动归类。" : "暂无可撤销的自动归类记录。";
        }
        catch (Exception ex)
        {
            ViewModel.OrganizeStatusMessage = $"撤销归类失败：{ex.Message}";
        }
    }

    private async void OnBuildPhysicalPlanClick(object sender, RoutedEventArgs e)
    {
        try
        {
            PhysicalConfirmCheck.IsChecked = false;
            using var doc = await SendCoreIpcAsync("""{"method":"organize.buildPhysicalPlan"}""");
            if (doc is null) return;

            ViewModel.PendingPhysicalBatchId = doc.RootElement.GetProperty("batchId").GetString() ?? "";
            ViewModel.PendingPhysicalConfirmToken = doc.RootElement.GetProperty("confirmToken").GetString() ?? "";
            ViewModel.PhysicalPreviewItems.Clear();

            foreach (var el in doc.RootElement.GetProperty("items").EnumerateArray())
            {
                string status = el.GetProperty("status").GetString() ?? "";
                bool exec = status == "PENDING";
                ViewModel.PhysicalPreviewItems.Add(new PhysicalPreviewRow
                {
                    OpId = el.GetProperty("opId").GetInt64(),
                    DisplayName = el.GetProperty("displayName").GetString() ?? "",
                    TargetSummary = $"→ {el.GetProperty("dstPath").GetString()}",
                    IsExecutable = exec,
                    Included = exec,
                });
            }

            int execCount = doc.RootElement.GetProperty("executableCount").GetInt32();
            int conflictCount = doc.RootElement.GetProperty("conflictCount").GetInt32();
            ViewModel.ArchiveStatusMessage = $"归档清单已生成：可归档 {execCount} 项、同名冲突自动跳过 {conflictCount} 项。核对无误后勾选下方确认框即可执行。";
            UpdateEmptyStateHints();
        }
        catch (Exception ex)
        {
            ViewModel.ArchiveStatusMessage = $"生成归档清单失败：{ex.Message}";
        }
    }

    private async void OnExecutePhysicalClick(object sender, RoutedEventArgs e)
    {
        if (PhysicalConfirmCheck.IsChecked != true)
        {
            ViewModel.ArchiveStatusMessage = "请先勾选下方确认框，确认核对过归档清单。";
            return;
        }
        if (string.IsNullOrEmpty(ViewModel.PendingPhysicalBatchId) || string.IsNullOrEmpty(ViewModel.PendingPhysicalConfirmToken))
        {
            ViewModel.ArchiveStatusMessage = "请先点击「预览归档」。";
            return;
        }

        try
        {
            List<long> excluded = ViewModel.PhysicalPreviewItems
                .Where(x => x.IsExecutable && !x.Included)
                .Select(x => x.OpId)
                .ToList();

            string req = JsonSerializer.Serialize(new
            {
                method = "organize.executePhysical",
                batchId = ViewModel.PendingPhysicalBatchId,
                confirmToken = ViewModel.PendingPhysicalConfirmToken,
                excludedOpIds = excluded,
            });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;

            PhysicalConfirmCheck.IsChecked = false;
            ViewModel.PendingPhysicalConfirmToken = string.Empty;

            ViewModel.PhysicalPreviewItems.Clear();
            UpdateEmptyStateHints();
            int succ = doc.RootElement.GetProperty("succeeded").GetInt32();
            int skip = doc.RootElement.GetProperty("skipped").GetInt32();
            int fail = doc.RootElement.GetProperty("failed").GetInt32();
            ViewModel.ArchiveStatusMessage = $"文件归档完成：成功 {succ} 个、跳过 {skip} 个、失败 {fail} 个。可在「归档记录」中还原。";
        }
        catch (Exception ex)
        {
            ViewModel.ArchiveStatusMessage = $"执行文件归档失败：{ex.Message}";
        }
    }

    private async Task LoadHistoryAsync()
    {
        try
        {
            using var doc = await SendCoreIpcAsync("""{"method":"organize.listBatches"}""");
            if (doc is null) return;

            ViewModel.HistoryBatches.Clear();
            foreach (var el in doc.RootElement.GetProperty("batches").EnumerateArray())
            {
                string id = el.GetProperty("batchId").GetString() ?? "";
                string st = el.GetProperty("status").GetString() ?? "";
                int succ = el.GetProperty("succeededItems").GetInt32();
                int skip = el.GetProperty("skippedItems").GetInt32();
                ViewModel.HistoryBatches.Add(new BatchHistoryRow
                {
                    BatchId = $"归档记录 {id}",
                    SummaryLine = $"状态：{st} · 成功 {succ} 项 / 跳过 {skip} 项",
                });
            }
            ViewModel.HistoryStatusMessage = ViewModel.HistoryBatches.Count == 0
                ? "暂无归档记录。"
                : $"共找到 {ViewModel.HistoryBatches.Count} 条归档记录，选中任意一条可检查并还原。";
            UpdateEmptyStateHints();
        }
        catch (Exception ex)
        {
            ViewModel.HistoryStatusMessage = $"读取归档记录失败：{ex.Message}";
        }
    }

    private void OnRefreshHistoryClick(object sender, RoutedEventArgs e) => _ = LoadHistoryAsync();

    private async void OnPreviewUndoClick(object sender, RoutedEventArgs e)
    {
        if (BatchesListView.SelectedItem is not BatchHistoryRow selected)
        {
            ViewModel.HistoryStatusMessage = "请先在左侧列表点击选中一条归档记录。";
            return;
        }
        string rawBatchId = selected.BatchId.Replace("归档记录 ", "", StringComparison.Ordinal);
        try
        {
            string req = JsonSerializer.Serialize(new { method = "organize.previewUndoPhysical", batchId = rawBatchId });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;

            ViewModel.PendingUndoBatchId = rawBatchId;
            ViewModel.PendingUndoConfirmToken = doc.RootElement.GetProperty("confirmToken").GetString() ?? "";
            ViewModel.UndoPreviewItems.Clear();

            foreach (var el in doc.RootElement.GetProperty("items").EnumerateArray())
            {
                ViewModel.UndoPreviewItems.Add(new UndoPreviewRow
                {
                    OpId = el.GetProperty("opId").GetInt64(),
                    StatusLabel = $"[{el.GetProperty("undoStatus").GetString()}] {el.GetProperty("detail").GetString()}",
                    PathDetail = $"{el.GetProperty("currentPath").GetString()}  →  {el.GetProperty("srcPath").GetString()}",
                });
            }

            int ready = doc.RootElement.GetProperty("readyCount").GetInt32();
            int conflict = doc.RootElement.GetProperty("conflictCount").GetInt32();
            ViewModel.HistoryStatusMessage = $"检查完成：可安全还原 {ready} 个文件，同名冲突 {conflict} 个。";
            UpdateEmptyStateHints();
        }
        catch (Exception ex)
        {
            ViewModel.HistoryStatusMessage = $"检查失败：{ex.Message}";
        }
    }

    private async void OnExecuteUndoClick(object sender, RoutedEventArgs e)
    {
        if (string.IsNullOrEmpty(ViewModel.PendingUndoBatchId) || string.IsNullOrEmpty(ViewModel.PendingUndoConfirmToken))
        {
            ViewModel.HistoryStatusMessage = "请先点击「预览还原」。";
            return;
        }
        try
        {
            string req = JsonSerializer.Serialize(new
            {
                method = "organize.executeUndoPhysical",
                batchId = ViewModel.PendingUndoBatchId,
                confirmToken = ViewModel.PendingUndoConfirmToken,
            });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;

            ViewModel.PendingUndoConfirmToken = string.Empty;
            int restored = doc.RootElement.GetProperty("restored").GetInt32();
            int conflicts = doc.RootElement.GetProperty("conflicts").GetInt32();
            ViewModel.HistoryStatusMessage = $"还原完成：已将 {restored} 个文件放回原位，跳过冲突 {conflicts} 个。";
            await LoadHistoryAsync();
        }
        catch (Exception ex)
        {
            ViewModel.HistoryStatusMessage = $"执行还原失败：{ex.Message}";
        }
    }

    // ---- Wallpaper Multi-Area Editor Handlers ----

    private void LoadWallpaperTemplate(string templateId)
    {
        ViewModel.WallpaperAreas.Clear();
        List<(float x, float y, float w, float h)> rects = templateId switch
        {
            "2-split-h" => new() { (0f, 0f, 0.5f, 1f), (0.5f, 0f, 0.5f, 1f) },
            "2-split-v" => new() { (0f, 0f, 1f, 0.5f), (0f, 0.5f, 1f, 0.5f) },
            "3-asymmetric" => new() { (0f, 0f, 0.35f, 1f), (0.35f, 0f, 0.65f, 0.55f), (0.35f, 0.55f, 0.65f, 0.45f) },
            "4-quad" => new() { (0f, 0f, 0.5f, 0.5f), (0.5f, 0f, 0.5f, 0.5f), (0f, 0.5f, 0.5f, 0.5f), (0.5f, 0.5f, 0.5f, 0.5f) },
            "6-grid" => new()
            {
                (0f, 0f, 1f / 3f, 0.5f), (1f / 3f, 0f, 1f / 3f, 0.5f), (2f / 3f, 0f, 1f / 3f, 0.5f),
                (0f, 0.5f, 1f / 3f, 0.5f), (1f / 3f, 0.5f, 1f / 3f, 0.5f), (2f / 3f, 0.5f, 1f / 3f, 0.5f),
            },
            _ => new() { (0f, 0f, 1f, 1f) },
        };

        for (int i = 0; i < rects.Count; i++)
        {
            var r = rects[i];
            ViewModel.WallpaperAreas.Add(new WallpaperAreaItem
            {
                AreaId = $"area-{i + 1}",
                Label = $"第 {i + 1} 区块（占屏 {(int)(r.w * 100)}% × {(int)(r.h * 100)}%）",
                X = r.x,
                Y = r.y,
                W = r.w,
                H = r.h,
            });
        }
        WallpaperAreasList.SelectedIndex = 0;
    }

    private object BuildWallpaperSpecObject(int widthPx, int heightPx)
    {
        var areas = ViewModel.WallpaperAreas.Select(a =>
        {
            byte dimAlpha = (byte)Math.Clamp((int)Math.Round(a.DimPercent * 2.55), 0, 220);
            return new
            {
                areaId = a.AreaId,
                x = a.X,
                y = a.Y,
                w = a.W,
                h = a.H,
                imagePath = a.ImagePath,
                fitMode = a.FitMode,
                anchorX = 0.5f,
                anchorY = 0.5f,
                zoom = 1.0f,
                dimOverlayArgb = $"#{dimAlpha:X2}000000",
            };
        }).ToList();

        return new
        {
            monitorId = ViewModel.ActiveMonitorId,
            widthPx,
            heightPx,
            respectTaskbarWorkArea = RespectTaskbarSwitch.IsOn,
            canvasBackgroundArgb = "#FF121622",
            gutterPx = (float)GutterSlider.Value,
            areaCornerRadiusPx = (float)CornerRadiusSlider.Value,
            areas,
        };
    }

    private void SyncSelectedAreaControlsToItem()
    {
        if (WallpaperAreasList.SelectedItem is not WallpaperAreaItem area) return;
        if (FitModeCombo.SelectedItem is ComboBoxItem ci && ci.Tag is string mode)
        {
            area.FitMode = mode;
        }
        area.DimPercent = (int)AreaDimSlider.Value;
    }

    private void RenderWallpaperPreviewLocal()
    {
        try
        {
            SyncSelectedAreaControlsToItem();
            string specJson = JsonSerializer.Serialize(BuildWallpaperSpecObject(640, 360));
            string previewPath = Path.Combine(Path.GetTempPath(), $"deskmaster_wp_preview_{Environment.ProcessId}.png");
            EngineNative.RenderWallpaperPreview(specJson, previewPath);

            var bmp = new BitmapImage();
            using var fs = File.OpenRead(previewPath);
            bmp.SetSource(fs.AsRandomAccessStream());
            WallpaperPreviewImage.Source = bmp;
        }
        catch (Exception ex)
        {
            ViewModel.WallpaperStatusMessage = $"预览生成失败：{ex.Message}";
        }
    }

    private void OnSelectWallpaperTemplateClick(object sender, RoutedEventArgs e)
    {
        if (sender is Button btn && btn.Tag is string tpl)
        {
            LoadWallpaperTemplate(tpl);
            RenderWallpaperPreviewLocal();
            ViewModel.WallpaperStatusMessage = "已切换壁纸分块模板，点击左侧区块可分别挑选图片。";
        }
    }

    private void OnWallpaperAreaSelected(object sender, SelectionChangedEventArgs e)
    {
        if (WallpaperAreasList.SelectedItem is WallpaperAreaItem area)
        {
            AreaDimSlider.Value = area.DimPercent;
            FitModeCombo.SelectedIndex = area.FitMode switch
            {
                "fit" => 1,
                "stretch" => 2,
                "tile" => 3,
                _ => 0,
            };
        }
    }

    private async void OnPickAreaImageClick(object sender, RoutedEventArgs e)
    {
        if (WallpaperAreasList.SelectedItem is not WallpaperAreaItem area) return;
        var picker = new FileOpenPicker();
        InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(_window));
        picker.FileTypeFilter.Add(".png");
        picker.FileTypeFilter.Add(".jpg");
        picker.FileTypeFilter.Add(".jpeg");
        picker.FileTypeFilter.Add(".bmp");
        picker.FileTypeFilter.Add(".webp");
        var file = await picker.PickSingleFileAsync();
        if (file is not null)
        {
            area.ImagePath = file.Path;
            RenderWallpaperPreviewLocal();
            ViewModel.WallpaperStatusMessage = $"已为「{area.Label}」选定图片：{file.Name}";
        }
    }

    private void OnRenderWallpaperPreviewClick(object sender, RoutedEventArgs e)
    {
        RenderWallpaperPreviewLocal();
        ViewModel.WallpaperStatusMessage = "已刷新分块壁纸预览。";
    }

    private async void OnApplyWallpaperClick(object sender, RoutedEventArgs e)
    {
        try
        {
            SyncSelectedAreaControlsToItem();
            string req = JsonSerializer.Serialize(new
            {
                method = "wallpaper.applyCanvas",
                spec = BuildWallpaperSpecObject(ViewModel.ActiveMonitorWidth, ViewModel.ActiveMonitorHeight),
            });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;
            bool ok = doc.RootElement.GetProperty("ok").GetBoolean();
            ViewModel.WallpaperStatusMessage = ok
                ? "已应用分块壁纸。"
                : "壁纸应用未能完成，已自动保留系统原壁纸。";
        }
        catch (Exception ex)
        {
            ViewModel.WallpaperStatusMessage = $"壁纸应用失败：{ex.Message}";
        }
    }

    private async void OnAlignGroupsToWallpaperClick(object sender, RoutedEventArgs e)
    {
        try
        {
            string req = JsonSerializer.Serialize(new
            {
                method = "wallpaper.alignGroupsToAreas",
                spec = BuildWallpaperSpecObject(ViewModel.ActiveMonitorWidth, ViewModel.ActiveMonitorHeight),
            });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;
            ViewModel.WallpaperStatusMessage = "卡片已与壁纸区块对齐。";
        }
        catch (Exception ex)
        {
            ViewModel.WallpaperStatusMessage = $"对齐卡片失败：{ex.Message}";
        }
    }

    private async void OnClearWallpaperCacheClick(object sender, RoutedEventArgs e)
    {
        try
        {
            using var doc = await SendCoreIpcAsync("""{"method":"wallpaper.clearInactiveCache"}""");
            if (doc is null) return;
            int removed = doc.RootElement.GetProperty("removedEntries").GetInt32();
            ViewModel.WallpaperStatusMessage = $"已清理 {removed} 份旧壁纸缓存（当前桌面壁纸受保护未被删除）。";
        }
        catch (Exception ex)
        {
            ViewModel.WallpaperStatusMessage = $"清理缓存失败：{ex.Message}";
        }
    }

    private async void OnRestoreOriginalWallpaperClick(object sender, RoutedEventArgs e)
    {
        try
        {
            using var doc = await SendCoreIpcAsync("""{"method":"wallpaper.restoreOriginal"}""");
            if (doc is null) return;
            ViewModel.WallpaperStatusMessage = doc.RootElement.GetProperty("ok").GetBoolean()
                ? "已恢复你原来的系统壁纸。"
                : "当前已经是原来的系统壁纸。";
        }
        catch (Exception ex)
        {
            ViewModel.WallpaperStatusMessage = $"恢复原壁纸失败：{ex.Message}";
        }
    }

    // ---- Theme & Scene Profile Handlers ----

    private async void OnSwitchProfileClick(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn || btn.Tag is not string pid) return;
        try
        {
            string req = JsonSerializer.Serialize(new { method = "profile.switch", profileId = pid });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;
            ViewModel.SettingsStatusMessage = $"已切换到场景：{btn.Content}";
            await RefreshHomeAsync();
        }
        catch (Exception ex)
        {
            ViewModel.SettingsStatusMessage = $"切换场景失败：{ex.Message}";
        }
    }

    private async void OnSelectThemeClick(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn || btn.Tag is not string tid) return;
        ViewModel.SelectedThemeId = tid;
        try
        {
            // Apply the preset with its authentic built-in radius & blur first, then sync sliders!
            string req = JsonSerializer.Serialize(new { method = "theme.apply", themeId = tid });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;

            if (doc.RootElement.TryGetProperty("staticBlurEnabled", out var sb))
            {
                StaticBlurSwitch.IsOn = sb.GetBoolean();
            }
            if (doc.RootElement.TryGetProperty("staticBlurRadiusPx", out var br))
            {
                BlurRadiusSlider.Value = br.GetInt32();
            }
            if (doc.RootElement.TryGetProperty("groupCornerRadiusDip", out var cr))
            {
                ThemeCornerSlider.Value = cr.GetDouble();
            }

            string friendly = MainViewModel.GetFriendlyThemeName(tid);
            ViewModel.ActiveThemeBadge = $"当前主题：{friendly}";
            ViewModel.SettingsStatusMessage = $"已应用「{friendly}」主题。";
        }
        catch (Exception ex)
        {
            ViewModel.SettingsStatusMessage = $"切换主题失败：{ex.Message}";
        }
    }

    private async void OnApplyThemeParamsClick(object sender, RoutedEventArgs e)
    {
        try
        {
            string req = JsonSerializer.Serialize(new
            {
                method = "theme.apply",
                themeId = ViewModel.SelectedThemeId,
                staticBlurEnabled = StaticBlurSwitch.IsOn,
                staticBlurRadiusPx = (int)BlurRadiusSlider.Value,
                groupCornerRadiusDip = (float)ThemeCornerSlider.Value,
            });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;
            string friendly = MainViewModel.GetFriendlyThemeName(ViewModel.SelectedThemeId);
            ViewModel.SettingsStatusMessage = $"已更新「{friendly}」主题设置。";
        }
        catch (Exception ex)
        {
            ViewModel.SettingsStatusMessage = $"应用主题设置失败：{ex.Message}";
        }
    }
}
