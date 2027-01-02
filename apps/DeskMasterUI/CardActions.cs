using Microsoft.UI.Xaml;
using Microsoft.UI.Xaml.Controls;
using System.Text.Json;

namespace DeskMasterUI;

public sealed partial class MainWindowContent
{
    private ContentDialog CardDialog(string title, UIElement content, string action) => new()
    {
        XamlRoot = this.XamlRoot,
        RequestedTheme = ElementTheme.Dark,
        Title = title,
        PrimaryButtonText = action,
        CloseButtonText = "取消",
        DefaultButton = ContentDialogButton.Primary,
        Content = content
    };

    private async Task ApplyCardActionAsync(object request, string message)
    {
        using var doc = await SendCoreIpcAsync(JsonSerializer.Serialize(request));
        if (doc is null) return;
        if (!doc.RootElement.GetProperty("ok").GetBoolean())
        {
            ViewModel.CardActionMessage = "卡片或文件已变化，请刷新后重试。";
            return;
        }
        await RefreshHomeAsync();
        ViewModel.CardActionMessage = message;
    }

    private async void OnResizeCardClick(object sender, RoutedEventArgs e)
    {
        if (sender is not Button { Tag: string id }) return;
        try
        {
            await ViewModel.RefreshCardsListAsync(_pipeName);
            var card = ViewModel.DesktopCards.FirstOrDefault(c => c.GroupId == id);
            if (card is null) return;
            if (card.Locked)
            {
                ViewModel.CardActionMessage = "请先右键桌面卡片的标题栏，取消锁定位置和大小。";
                return;
            }

            var body = new StackPanel { Spacing = 12, MinWidth = 300 };
            Slider AddSlider(string title, double ratio, int min)
            {
                var slider = new Slider { Minimum = min, Maximum = 100, StepFrequency = 1, Value = Math.Round(ratio * 100) };
                slider.Header = $"{title}   {slider.Value:0}%";
                slider.ValueChanged += (_, args) => slider.Header = $"{title}   {args.NewValue:0}%";
                body.Children.Add(slider);
                return slider;
            }
            var w = AddSlider("宽度", card.WidthRatio, 10);
            var h = AddSlider("高度", card.HeightRatio, 8);
            body.Children.Add(new TextBlock { Text = "按桌面可用区域计算，自动保留最小操作空间。", Opacity = 0.75, TextWrapping = TextWrapping.Wrap });
            if (await CardDialog($"调整大小 · {card.Title}", body, "应用大小").ShowAsync() != ContentDialogResult.Primary) return;
            await ApplyCardActionAsync(new { method = "group.resize", groupId = id, width = w.Value / 100, height = h.Value / 100 },
                "已调整卡片大小。");
        }
        catch (Exception ex) { ViewModel.CardActionMessage = $"调整失败：{ex.Message}"; }
    }

    private async void OnAddToolClick(object sender, RoutedEventArgs e)
    {
        try
        {
            using var doc = await SendCoreIpcAsync("""{"method":"tool.list"}""");
            if (doc is null) return;
            var choices = new ListView { SelectionMode = ListViewSelectionMode.Single, MaxHeight = 368, MinWidth = 312 };
            foreach (var tool in doc.RootElement.GetProperty("tools").EnumerateArray())
            {
                var row = new StackPanel { Spacing = 3, Margin = new Thickness(6, 7, 6, 7), Tag = tool.GetProperty("id").GetString() };
                row.Children.Add(new TextBlock { Text = tool.GetProperty("name").GetString(), FontSize = 16, FontWeight = Microsoft.UI.Text.FontWeights.SemiBold });
                row.Children.Add(new TextBlock { Text = tool.GetProperty("description").GetString(), FontSize = 12, Opacity = 0.75, TextWrapping = TextWrapping.Wrap });
                choices.Items.Add(row);
            }
            choices.SelectedIndex = 0;
            var dialog = CardDialog("添加工具卡片", choices, "添加");
            if (await dialog.ShowAsync() != ContentDialogResult.Primary || choices.SelectedItem is not StackPanel selected) return;
            string name = ((TextBlock)selected.Children[0]).Text;
            await ApplyCardActionAsync(new { method = "tool.create", toolId = (string)selected.Tag },
                $"已添加「{name}」。可在桌面拖动标题栏或调整大小。");
        }
        catch (Exception ex) { ViewModel.CardActionMessage = $"添加工具卡片失败：{ex.Message}"; }
    }

    private async void OnAssignItemsClick(object sender, RoutedEventArgs e)
    {
        try
        {
            await ViewModel.RefreshCardsListAsync(_pipeName);
            using var doc = await SendCoreIpcAsync("""{"method":"desktop.items"}""");
            if (doc is null) return;
            var items = doc.RootElement.GetProperty("items").EnumerateArray()
                .OrderBy(item => item.GetProperty("name").GetString()).ToList();
            var body = new StackPanel { Spacing = 10, MinWidth = 320 };
            var target = new ComboBox { Header = "归入卡片", HorizontalAlignment = HorizontalAlignment.Stretch };
            foreach (var card in ViewModel.DesktopCards.Where(c => c.CardType == "virtual"))
            {
                target.Items.Add(new ComboBoxItem { Tag = card.GroupId, Content = card.Title });
            }
            target.Items.Add(new ComboBoxItem { Tag = "+", Content = "＋ 新建分组卡片并归入" });
            target.Items.Add(new ComboBoxItem { Tag = "-", Content = "取消手动归类，下次按规则整理" });
            target.SelectedIndex = target.Items.Count - 2;
            var name = new TextBox { PlaceholderText = "输入新卡片名称", MaxLength = 128 };
            var search = new TextBox { PlaceholderText = "搜索桌面图标或所属卡片" };
            var rows = new StackPanel();
            var scroll = new ScrollViewer { Content = rows, MaxHeight = 235, HorizontalScrollMode = ScrollMode.Disabled };
            var hint = new TextBlock { FontSize = 12, Opacity = 0.8, TextWrapping = TextWrapping.Wrap };
            body.Children.Add(target);
            body.Children.Add(name);
            body.Children.Add(search);
            body.Children.Add(scroll);
            body.Children.Add(hint);
            var dialog = CardDialog("手动归类", body, "确认归类");
            string Mode() => ((ComboBoxItem)target.SelectedItem).Tag as string ?? "";
            var selected = new HashSet<string>();
            void Update()
            {
                name.Visibility = Mode() == "+" ? Visibility.Visible : Visibility.Collapsed;
                dialog.IsPrimaryButtonEnabled = selected.Count > 0 && (Mode() != "+" || !string.IsNullOrWhiteSpace(name.Text));
                hint.Text = $"已选 {selected.Count} / {items.Count} 项  ·  文件保留在原处";
            }
            target.SelectionChanged += (_, _) => Update();
            name.TextChanged += (_, _) => Update();
            var filters = new List<(CheckBox Box, string Label)>();
            foreach (var item in items)
            {
                string id = item.GetProperty("id").GetString()!;
                string label = item.GetProperty("name").GetString() ?? "";
                string group = item.GetProperty("group").GetString() ?? "";
                var text = new StackPanel { Margin = new Thickness(4, 4, 0, 4) };
                text.Children.Add(new TextBlock { Text = label, TextTrimming = TextTrimming.CharacterEllipsis });
                text.Children.Add(new TextBlock { Text = item.GetProperty("manual").GetBoolean() ? $"{group}  ·  已手动归类" : group, FontSize = 12, Opacity = 0.7 });
                var box = new CheckBox { Content = text, HorizontalAlignment = HorizontalAlignment.Stretch };
                ToolTipService.SetToolTip(box, id);
                box.Checked += (_, _) => { selected.Add(id); Update(); };
                box.Unchecked += (_, _) => { selected.Remove(id); Update(); };
                rows.Children.Add(box);
                filters.Add((box, label + " " + group));
            }
            search.TextChanged += (_, _) =>
            {
                foreach (var (box, label) in filters)
                    box.Visibility = label.Contains(search.Text.Trim(), StringComparison.CurrentCultureIgnoreCase) ? Visibility.Visible : Visibility.Collapsed;
            };
            Update();
            if (await dialog.ShowAsync() != ContentDialogResult.Primary) return;
            string mode = Mode();
            var request = new { method = "group.assign", itemIds = selected.ToArray(), release = mode == "-",
                groupId = mode is "+" or "-" ? "" : mode, newTitle = mode == "+" ? name.Text.Trim() : "" };
            using var result = await SendCoreIpcAsync(JsonSerializer.Serialize(request));
            if (result is null) return;
            if (!result.RootElement.GetProperty("ok").GetBoolean())
            {
                ViewModel.OrganizeStatusMessage = "卡片或图标已变化，请重新选择图标。";
                return;
            }
            ViewModel.VirtualPreviewItems.Clear();
            await RefreshHomeAsync();
            ViewModel.OrganizeStatusMessage = mode == "-" ? $"已取消 {selected.Count} 项手动归类。" : $"已手动归类 {selected.Count} 项。";
        }
        catch (Exception ex) { ViewModel.OrganizeStatusMessage = $"手动归类失败：{ex.Message}"; }
    }
}
