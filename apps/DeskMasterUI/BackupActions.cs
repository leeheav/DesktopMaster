using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using System.Text.Json;
using Windows.Storage.Pickers;
using WinRT.Interop;

namespace DeskMasterUI;

public sealed partial class MainWindowContent
{
    private async Task<JsonElement> BackupRequestAsync(object request)
    {
        using var reply = await SendCoreIpcAsync(JsonSerializer.Serialize(request));
        if (reply is null) throw new InvalidOperationException("请先启动桌面大师主程序，再从托盘打开本页。");
        var result = reply.RootElement;
        if (result.GetProperty("ok").GetBoolean()) return result.Clone();
        var code = result.TryGetProperty("error", out var error) ? error.GetString() : null;
        throw new InvalidOperationException(code switch
        {
            "invalid_config" => "备份损坏、版本不兼容或缺少桌面布局，请选择其他备份。",
            "source_not_found" => "找不到备份文件，请检查文件位置。",
            "invalid_target_path" => "请另选一个 JSON 文件，避开运行配置和本机还原点。",
            "preview_expired" => "预览已失效，请重新选择备份。",
            "backup_failed" => "无法创建恢复前的还原点，已停止导入。请检查磁盘空间和写入权限。",
            "apply_failed" => "应用备份失败，已恢复原配置。",
            "rollback_failed" => "自动回退失败，请重启后从「上次恢复前的桌面」恢复。",
            "save_failed" or "export_failed" => "写入失败，请检查磁盘空间和文件权限。",
            _ => "当前无法完成操作，请检查主程序是否正常运行。"
        });
    }

    private void ShowBackupMessage(string message, InfoBarSeverity severity)
    {
        BackupFeedback.Severity = severity;
        BackupFeedback.Message = message;
        BackupFeedback.IsOpen = true;
        BackupPanel.ChangeView(null, 0, null);
    }

    private static string BackupTime(JsonElement data) =>
        DateTimeOffset.TryParse(data.GetProperty("updatedAtUtc").GetString(), out var time)
            ? time.ToLocalTime().ToString("yyyy-MM-dd HH:mm:ss") : "时间未知";

    private async Task RefreshBackupStatusAsync()
    {
        try
        {
            var status = await BackupRequestAsync(new { method = "config.backupStatus" });
            var theme = MainViewModel.GetFriendlyThemeName(status.GetProperty("themeId").GetString()!);
            BackupSummary.Text = $"当前桌面   ·   {status.GetProperty("groupCount")} 张卡片   ·   {theme}";
            void UpdateSlot(string key, Button restore, TextBlock label, string empty)
            {
                var data = status.GetProperty(key);
                restore.IsEnabled = data.ValueKind == JsonValueKind.Object;
                label.Text = restore.IsEnabled ? $"{BackupTime(data)}   ·   {data.GetProperty("groupCount")} 张卡片" : empty;
            }
            UpdateSlot("manual", RestoreManual, ManualSummary, "尚未手动保存");
            UpdateSlot("previous", RestorePrevious, PreviousSummary, "每次导入或恢复前自动保存一份");
        }
        catch (Exception ex)
        {
            BackupSummary.Text = "无法读取当前桌面";
            RestoreManual.IsEnabled = RestorePrevious.IsEnabled = false;
            ShowBackupMessage(ex.Message, InfoBarSeverity.Error);
        }
    }

    private async void OnBackupClick(object sender, RoutedEventArgs e)
    {
        if (sender is not Button { Tag: string action } || !BackupPanel.IsEnabled) return;
        BackupPanel.IsEnabled = false;
        BackupFeedback.IsOpen = false;
        try
        {
            if (string.IsNullOrEmpty(_pipeName)) throw new InvalidOperationException("请从桌面大师托盘图标打开设置。");
            switch (action)
            {
                case "save":
                    await BackupRequestAsync(new { method = "config.save" });
                    ShowBackupMessage("已保存当前配置，可随时选择「恢复手动保存」。", InfoBarSeverity.Success);
                    break;
                case "export":
                    var picker = new FileSavePicker { SuggestedFileName = $"桌面大师-{DateTime.Now:yyyyMMdd-HHmmss}" };
                    InitializeWithWindow.Initialize(picker, WindowNative.GetWindowHandle(_window));
                    picker.FileTypeChoices.Add("桌面大师配置备份", new List<string> { ".json" });
                    var file = await picker.PickSaveFileAsync();
                    if (file is null) return;
                    await BackupRequestAsync(new { method = "config.exportFile", targetPath = file.Path });
                    ShowBackupMessage($"已导出至 {file.Path}", InfoBarSeverity.Success);
                    break;
                case "import":
                    var open = new FileOpenPicker();
                    InitializeWithWindow.Initialize(open, WindowNative.GetWindowHandle(_window));
                    open.FileTypeFilter.Add(".json");
                    var source = await open.PickSingleFileAsync();
                    if (source is null) return;
                    await PreviewRestoreAsync(source.Name, new { method = "config.previewImport", sourcePath = source.Path });
                    break;
                case "manual":
                case "previous":
                    await PreviewRestoreAsync(action == "manual" ? "上次手动保存" : "上次恢复前的桌面",
                        new { method = "config.previewImport", slot = action });
                    break;
            }
        }
        catch (Exception ex) { ShowBackupMessage(ex.Message, InfoBarSeverity.Error); }
        finally
        {
            BackupPanel.IsEnabled = true;
            await RefreshBackupStatusAsync();
        }
    }

    private async Task PreviewRestoreAsync(string name, object request)
    {
        var data = await BackupRequestAsync(request);
        string Field(string key) => data.GetProperty(key).ToString();
        string Theme(string key) => MainViewModel.GetFriendlyThemeName(Field(key));
        var body = new StackPanel { Spacing = 10, MinWidth = 320 };
        void Line(string text, double opacity = 1) => body.Children.Add(
            new TextBlock { Text = text, TextWrapping = TextWrapping.Wrap, Opacity = opacity });
        Line($"{name}  ·  {BackupTime(data)}", 0.78);
        Line($"卡片数量    {Field("currentCount")} → {Field("groupCount")} 张");
        Line($"新增 {Field("added")} 张   ·   更新 {Field("changed")} 张   ·   移除 {Field("removed")} 张");
        Line($"其中有 {Field("toolCount")} 张工具卡片、{Field("portalCount")} 张文件夹卡片。", 0.78);
        Line($"已有图标中，{Field("reassigned")} 项的归类设置将更新。");
        Line($"主题    {Theme("currentThemeId")} → {Theme("themeId")}");
        Line($"场景    {Field("profile")}" + (data.GetProperty("hideAll").GetBoolean() ? "（会隐藏卡片）" : ""));
        Line("恢复将替换当前布局、图标归类和备忘录，先自动保存一份当前配置。桌面文件和系统壁纸保持原样。", 0.82);
        var dialog = CardDialog("恢复预览", body, "确认恢复");
        dialog.DefaultButton = ContentDialogButton.Close;
        if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;

        await BackupRequestAsync(new { method = "config.importFile", previewId = data.GetProperty("previewId").GetUInt64() });
        ViewModel.VirtualPreviewItems.Clear();
        ViewModel.PhysicalPreviewItems.Clear();
        ViewModel.UndoPreviewItems.Clear();
        ViewModel.LastVirtualSnapshotId = string.Empty;
        ViewModel.PendingPhysicalBatchId = ViewModel.PendingPhysicalConfirmToken = string.Empty;
        ViewModel.PendingUndoBatchId = ViewModel.PendingUndoConfirmToken = string.Empty;
        if (PhysicalConfirmCheck != null) PhysicalConfirmCheck.IsChecked = false;
        ViewModel.CardActionMessage = string.Empty;
        ViewModel.OrganizeStatusMessage = "已恢复桌面配置，请重新预览归类。";
        ViewModel.ArchiveStatusMessage = "已恢复桌面配置，请重新预览归档。";
        ViewModel.SettingsStatusMessage = "已恢复备份中的主题和场景。";
        await RefreshHomeAsync();
        ShowBackupMessage("已恢复桌面配置。如需撤回，请选择「回到恢复前」。", InfoBarSeverity.Success);
    }
}
