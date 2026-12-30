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

public sealed partial class DesktopCardRow : ObservableObject
{
    public string GroupId { get; init; } = string.Empty;
    public string CardType { get; init; } = "virtual";
    public int ItemCount { get; init; }

    [ObservableProperty]
    private string _editableTitle = string.Empty;

    public string IconGlyph => CardType == "portal" ? "\uE8F4" : "\uE80F";
    public string MetaBadge => CardType == "portal" ? $"文件夹窗口 · {ItemCount} 项" : $"桌面卡片 · {ItemCount} 项";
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

    public string ImageDisplay => string.IsNullOrEmpty(ImagePath) ? "点击右侧「为选中区块挑选图片」选择美图" : Path.GetFileName(ImagePath);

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
    private string _cardActionMessage = string.Empty;

    [ObservableProperty]
    private string _organizeStatusMessage = "选择下方任意整理方式：推荐先使用「智能卡片归类」，完全不移动电脑里的真实文件。";

    [ObservableProperty]
    private string _historyStatusMessage = "如果你执行过「真实归档进文件夹」，可以在这里随时一键还原。";

    [ObservableProperty]
    private string _wallpaperStatusMessage = "选好布局并给每个区块挑一张图，桌面大师会离线合成为高清壁纸，零常驻耗电。";

    [ObservableProperty]
    private string _settingsStatusMessage = "点击任意主题卡片即可实时切换桌面外观，支持工作 / 游戏 / 投屏快捷场景。";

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
    public string SelectedThemeId { get; set; } = "theme-ios-liquid-glass";

    public static string GetFriendlyThemeName(string themeId)
    {
        return ThemeDisplayNames.TryGetValue(themeId, out string? name) ? name : themeId;
    }

    public async Task RefreshAllAsync(string? pipeName, string? smokeReportPath = null)
    {
        string engineJson = string.Empty;
        try
        {
            _ = EngineNative.GetApiVersion();
            _ = EngineNative.GetVersionString();
            engineJson = EngineNative.RunSelfCheck();
        }
        catch
        {
            engineJson = string.Empty;
        }

        string coreJson = string.Empty;
        if (!string.IsNullOrWhiteSpace(pipeName))
        {
            try
            {
                var client = new IpcPipeClient(pipeName);
                coreJson = await client.SendRequestAsync("""{"method":"core.getRuntimeState"}""", requestId: 1);
                using var stateDoc = JsonDocument.Parse(coreJson);
                var root = stateDoc.RootElement;
                int groupCount = root.TryGetProperty("groupCount", out var gc) ? gc.GetInt32() : 0;
                int itemCount = root.TryGetProperty("itemCount", out var ic) ? ic.GetInt32() : 0;
                string themeId = root.TryGetProperty("activeThemeId", out var tid) ? (tid.GetString() ?? "theme-ios-liquid-glass") : "theme-ios-liquid-glass";
                bool fencesVis = root.TryGetProperty("fencesVisible", out var fv) && fv.GetBoolean();

                SelectedThemeId = themeId;
                ActiveThemeBadge = $"当前主题：{GetFriendlyThemeName(themeId)}";
                LiveStatusBadge = fencesVis ? "桌面卡片已显示" : "桌面卡片已隐藏";
                HomeSummaryLine = $"你的桌面共有 {groupCount} 张卡片，收纳了 {itemCount} 个常用图标与文件。双击桌面空白处可快速显隐全部卡片。";

                string monJson = await client.SendRequestAsync("""{"method":"wallpaper.getMonitors"}""", requestId: 2);
                using var monDoc = JsonDocument.Parse(monJson);
                if (monDoc.RootElement.TryGetProperty("monitors", out var mons) && mons.GetArrayLength() > 0)
                {
                    var m0 = mons[0];
                    ActiveMonitorId = m0.GetProperty("monitorId").GetString() ?? "default-primary";
                    ActiveMonitorWidth = m0.GetProperty("widthPx").GetInt32();
                    ActiveMonitorHeight = m0.GetProperty("heightPx").GetInt32();
                }

                await RefreshCardsListAsync(pipeName);
            }
            catch
            {
                LiveStatusBadge = "未连接到主程序";
                HomeSummaryLine = "当前以独立预览模式打开。请先运行「桌面大师 (DeskMasterCore.exe)」，再从右下角托盘图标打开本界面。";
            }
        }
        else
        {
            LiveStatusBadge = "独立预览模式";
            HomeSummaryLine = "当前以独立模式打开。建议先启动桌面大师主程序，再从桌面右键或托盘图标打开设置中心。";
        }

        if (!string.IsNullOrEmpty(smokeReportPath))
        {
            var report = new
            {
                engine = string.IsNullOrEmpty(engineJson) ? (JsonElement?)null : JsonSerializer.Deserialize<JsonElement>(engineJson),
                coreRuntime = string.IsNullOrEmpty(coreJson) ? (JsonElement?)null : JsonSerializer.Deserialize<JsonElement>(coreJson),
            };
            File.WriteAllText(smokeReportPath, JsonSerializer.Serialize(report));
        }
    }

    public async Task RefreshCardsListAsync(string? pipeName)
    {
        if (string.IsNullOrWhiteSpace(pipeName))
        {
            return;
        }
        var client = new IpcPipeClient(pipeName);
        string resp = await client.SendRequestAsync("""{"method":"group.list"}""", requestId: 3);
        using var doc = JsonDocument.Parse(resp);
        if (!doc.RootElement.TryGetProperty("groups", out var groupsEl))
        {
            return;
        }

        DesktopCards.Clear();
        foreach (var g in groupsEl.EnumerateArray())
        {
            DesktopCards.Add(new DesktopCardRow
            {
                GroupId = g.GetProperty("id").GetString() ?? "",
                EditableTitle = g.GetProperty("title").GetString() ?? "",
                CardType = g.GetProperty("type").GetString() ?? "virtual",
                ItemCount = g.GetProperty("itemCount").GetInt32(),
            });
        }
    }
}

public sealed partial class MainWindow : Window
{
    private readonly string? _pipeName;
    public MainViewModel ViewModel { get; } = new();

    public MainWindow(string? pipeName = null, string initialRoute = "home", string? smokeReportPath = null)
    {
        _pipeName = pipeName;
        InitializeComponent();

        // iOS Liquid Glass translucent backdrop: prefer DesktopAcrylicBackdrop over Mica
        if (DesktopAcrylicController.IsSupported())
        {
            SystemBackdrop = new DesktopAcrylicBackdrop();
        }
        else if (MicaController.IsSupported())
        {
            SystemBackdrop = new MicaBackdrop();
        }

        ExtendsContentIntoTitleBar = true;
        SetTitleBar(AppTitleBar);
        AppWindow.Resize(new SizeInt32(1100, 760));
        LoadWallpaperTemplate("3-asymmetric");

        string normalized = NormalizeRoute(initialRoute);
        SelectNavItem(normalized);
        ShowPanel(normalized);

        _ = InitializeAsync(smokeReportPath);
    }

    private async Task InitializeAsync(string? smokeReportPath)
    {
        await ViewModel.RefreshAllAsync(_pipeName, smokeReportPath);
        UpdateEmptyStateHints();
    }

    private static string NormalizeRoute(string route)
    {
        return route.ToLowerInvariant() switch
        {
            "organize" => "organize",
            "themes" or "settings" => "themes",
            "wallpaper" => "wallpaper",
            "history" => "history",
            _ => "home",
        };
    }

    private void SelectNavItem(string normalizedRoute)
    {
        NavView.SelectedItem = normalizedRoute switch
        {
            "organize" => NavOrganize,
            "themes" => NavThemes,
            "wallpaper" => NavWallpaper,
            "history" => NavHistory,
            _ => NavHome,
        };
    }

    private void ShowPanel(string normalizedRoute)
    {
        HomePanel.Visibility = (normalizedRoute == "home") ? Visibility.Visible : Visibility.Collapsed;
        OrganizePanel.Visibility = (normalizedRoute == "organize") ? Visibility.Visible : Visibility.Collapsed;
        ThemesPanel.Visibility = (normalizedRoute == "themes") ? Visibility.Visible : Visibility.Collapsed;
        WallpaperPanel.Visibility = (normalizedRoute == "wallpaper") ? Visibility.Visible : Visibility.Collapsed;
        HistoryPanel.Visibility = (normalizedRoute == "history") ? Visibility.Visible : Visibility.Collapsed;
    }

    private void UpdateEmptyStateHints()
    {
        CardsEmptyHint.Visibility = ViewModel.DesktopCards.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        VirtualPreviewEmptyHint.Visibility = ViewModel.VirtualPreviewItems.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        PhysicalPreviewEmptyHint.Visibility = ViewModel.PhysicalPreviewItems.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        HistoryEmptyHint.Visibility = ViewModel.HistoryBatches.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
        UndoPreviewEmptyHint.Visibility = ViewModel.UndoPreviewItems.Count == 0 ? Visibility.Visible : Visibility.Collapsed;
    }

    private void OnNavSelectionChanged(NavigationView sender, NavigationViewSelectionChangedEventArgs args)
    {
        if (args.SelectedItem is NavigationViewItem item && item.Tag is string tag)
        {
            string normalized = NormalizeRoute(tag);
            ShowPanel(normalized);
            if (normalized == "history")
            {
                _ = LoadHistoryAsync();
            }
            else if (normalized == "wallpaper")
            {
                RenderWallpaperPreviewLocal();
            }
            else if (normalized == "home")
            {
                _ = RefreshHomeAsync();
            }
        }
    }

    private async Task RefreshHomeAsync()
    {
        await ViewModel.RefreshAllAsync(_pipeName);
        UpdateEmptyStateHints();
    }

    private async Task<JsonDocument?> SendCoreIpcAsync(string payloadJson)
    {
        if (string.IsNullOrWhiteSpace(_pipeName))
        {
            const string msg = "尚未连接到桌面大师主程序，请从右下角托盘图标打开本界面。";
            ViewModel.CardActionMessage = msg;
            ViewModel.OrganizeStatusMessage = msg;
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
        if (sender is Button btn && btn.Tag is string tag)
        {
            string normalized = NormalizeRoute(tag);
            SelectNavItem(normalized);
            ShowPanel(normalized);
            if (normalized == "wallpaper")
            {
                RenderWallpaperPreviewLocal();
            }
        }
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
            ViewModel.CardActionMessage = "已恢复 Windows 原生桌面图标显示。";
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
            string defaultName = $"我的卡片 {ViewModel.DesktopCards.Count + 1}";
            string req = JsonSerializer.Serialize(new { method = "group.createVirtual", title = defaultName });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;
            await Task.Delay(80);
            await RefreshHomeAsync();
            ViewModel.CardActionMessage = $"已新建卡片「{defaultName}」，你可以直接在下方修改它的名字。";
        }
        catch (Exception ex)
        {
            ViewModel.CardActionMessage = $"新建卡片失败：{ex.Message}";
        }
    }

    private async void OnAddFolderPortalClick(object sender, RoutedEventArgs e)
    {
        try
        {
            var picker = new FolderPicker();
            InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(this));
            picker.FileTypeFilter.Add("*");
            var folder = await picker.PickSingleFolderAsync();
            if (folder is null) return;

            string req = JsonSerializer.Serialize(new
            {
                method = "group.createPortal",
                title = folder.Name,
                directory = folder.Path,
            });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;
            await Task.Delay(100);
            await RefreshHomeAsync();
            ViewModel.CardActionMessage = $"已将文件夹「{folder.Name}」映射到桌面卡片，文件原位不动。";
        }
        catch (Exception ex)
        {
            ViewModel.CardActionMessage = $"添加文件夹窗口失败：{ex.Message}";
        }
    }

    private async void OnRenameCardClick(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn || btn.Tag is not string groupId) return;
        DesktopCardRow? card = ViewModel.DesktopCards.FirstOrDefault(c => c.GroupId == groupId);
        if (card is null) return;

        string trimmed = card.EditableTitle.Trim();
        if (string.IsNullOrEmpty(trimmed))
        {
            ViewModel.CardActionMessage = "卡片名字不能为空，请输入一个新的名字。";
            return;
        }

        try
        {
            string req = JsonSerializer.Serialize(new
            {
                method = "group.rename",
                groupId,
                newTitle = trimmed,
            });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;
            bool ok = doc.RootElement.TryGetProperty("ok", out var okEl) && okEl.GetBoolean();
            ViewModel.CardActionMessage = ok
                ? $"卡片已成功改名为「{trimmed}」，桌面已即时更新！"
                : "改名未能保存，请点击刷新后重试。";
        }
        catch (Exception ex)
        {
            ViewModel.CardActionMessage = $"改名失败：{ex.Message}";
        }
    }

    private async void OnDeleteCardClick(object sender, RoutedEventArgs e)
    {
        if (sender is not Button btn || btn.Tag is not string groupId) return;
        try
        {
            string req = JsonSerializer.Serialize(new { method = "group.delete", groupId });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;
            await Task.Delay(80);
            await RefreshHomeAsync();
            ViewModel.CardActionMessage = "已移除该桌面卡片（你的真实文件完好无损）。";
        }
        catch (Exception ex)
        {
            ViewModel.CardActionMessage = $"删除卡片失败：{ex.Message}";
        }
    }

    // ---- Organize & History Handlers ----

    private async void OnPreviewVirtualClick(object sender, RoutedEventArgs e)
    {
        try
        {
            using var doc = await SendCoreIpcAsync("""{"method":"organize.previewVirtual"}""");
            if (doc is null) return;

            var nameLookup = ViewModel.DesktopCards.ToDictionary(c => c.GroupId, c => c.EditableTitle);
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
            ViewModel.OrganizeStatusMessage = $"归类效果已生成：共 {ViewModel.VirtualPreviewItems.Count} 个项目，其中 {changed} 个将调整到更合适的卡片（不移动真实文件）。";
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
            ViewModel.LastVirtualSnapshotId = doc.RootElement.GetProperty("snapshotId").GetString() ?? "";
            ViewModel.OrganizeStatusMessage = "已完成桌面卡片智能归类！所有文件都在原位置，随时可点击「撤回上次」恢复。";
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
            ViewModel.OrganizeStatusMessage = ok ? "已撤回上次卡片归类，恢复原布局。" : "当前没有可撤回的归类记录。";
        }
        catch (Exception ex)
        {
            ViewModel.OrganizeStatusMessage = $"撤回失败：{ex.Message}";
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
            ViewModel.OrganizeStatusMessage = $"归档清单已生成：可归档 {execCount} 项、同名冲突自动跳过 {conflictCount} 项。核对无误后勾选下方确认框即可执行。";
            UpdateEmptyStateHints();
        }
        catch (Exception ex)
        {
            ViewModel.OrganizeStatusMessage = $"生成归档清单失败：{ex.Message}";
        }
    }

    private async void OnExecutePhysicalClick(object sender, RoutedEventArgs e)
    {
        if (PhysicalConfirmCheck.IsChecked != true)
        {
            ViewModel.OrganizeStatusMessage = "请先勾选下方确认框，确认核对过归档清单。";
            return;
        }
        if (string.IsNullOrEmpty(ViewModel.PendingPhysicalBatchId) || string.IsNullOrEmpty(ViewModel.PendingPhysicalConfirmToken))
        {
            ViewModel.OrganizeStatusMessage = "请先点击「生成归档预览清单」。";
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

            int succ = doc.RootElement.GetProperty("succeeded").GetInt32();
            int skip = doc.RootElement.GetProperty("skipped").GetInt32();
            int fail = doc.RootElement.GetProperty("failed").GetInt32();
            ViewModel.OrganizeStatusMessage = $"文件归档完成：成功 {succ} 个、跳过 {skip} 个、失败 {fail} 个。可随时在左侧「撤销记录」页一键还原。";
        }
        catch (Exception ex)
        {
            ViewModel.OrganizeStatusMessage = $"执行文件归档失败：{ex.Message}";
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
                ? "目前还没有真实文件归档记录。"
                : $"共找到 {ViewModel.HistoryBatches.Count} 条归档记录，选中任意一条可检查并还原。";
            UpdateEmptyStateHints();
        }
        catch (Exception ex)
        {
            ViewModel.HistoryStatusMessage = $"读取撤销记录失败：{ex.Message}";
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
            ViewModel.HistoryStatusMessage = "请先点击「检查选中记录能否还原」。";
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
        InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(this));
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
                ? "分块壁纸已成功应用到桌面，卡片液态磨砂背景也已同步更新！"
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
            ViewModel.WallpaperStatusMessage = "桌面卡片已按壁纸分块边界整齐对齐！";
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

    // ---- Theme, Scene Profile & Backup Handlers ----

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
            ViewModel.SettingsStatusMessage = $"桌面卡片已实时换肤为「{friendly}」！";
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
            ViewModel.SettingsStatusMessage = $"已将微调参数应用到「{friendly}」主题。";
        }
        catch (Exception ex)
        {
            ViewModel.SettingsStatusMessage = $"应用微调失败：{ex.Message}";
        }
    }

    private async void OnExportConfigClick(object sender, RoutedEventArgs e)
    {
        try
        {
            var picker = new FileSavePicker();
            InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(this));
            picker.FileTypeChoices.Add("桌面大师备份文件", new List<string> { ".json" });
            picker.SuggestedFileName = "桌面大师-配置备份";
            var file = await picker.PickSaveFileAsync();
            if (file is null) return;

            string req = JsonSerializer.Serialize(new { method = "config.exportFile", targetPath = file.Path });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;
            ViewModel.SettingsStatusMessage = doc.RootElement.GetProperty("ok").GetBoolean()
                ? $"布局与主题配置已备份至：{file.Path}"
                : "配置导出失败。";
        }
        catch (Exception ex)
        {
            ViewModel.SettingsStatusMessage = $"配置导出失败：{ex.Message}";
        }
    }

    private async void OnImportConfigClick(object sender, RoutedEventArgs e)
    {
        try
        {
            var picker = new FileOpenPicker();
            InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(this));
            picker.FileTypeFilter.Add(".json");
            var file = await picker.PickSingleFileAsync();
            if (file is null) return;

            string req = JsonSerializer.Serialize(new { method = "config.importFile", sourcePath = file.Path });
            using var doc = await SendCoreIpcAsync(req);
            if (doc is null) return;
            ViewModel.SettingsStatusMessage = doc.RootElement.GetProperty("ok").GetBoolean()
                ? "已成功恢复备份配置（导入前已自动保存当前配置副本）。"
                : "配置导入失败。";
        }
        catch (Exception ex)
        {
            ViewModel.SettingsStatusMessage = $"配置导入失败：{ex.Message}";
        }
    }
}
