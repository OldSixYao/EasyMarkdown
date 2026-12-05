using System.ComponentModel;
using System.IO;
using System.Text.Json;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Input;
using System.Windows.Threading;
using EasyMarkdown.Core;
using Microsoft.Win32;

namespace EasyMarkdown.Windows;

public partial class MainWindow : Window
{
    private const string FileFilter = "Markdown 文档|*.md;*.markdown;*.mdown;*.mkd|文本及配置文件|*.txt;*.json;*.jsonc;*.xml;*.yml;*.yaml;*.toml;*.ini;*.conf;*.cfg;*.env;*.properties|所有文件|*.*";
    private enum ViewMode { Reading, Source, Edit, FullPreview }

    private readonly DispatcherTimer diskTimer = new() { Interval = TimeSpan.FromMilliseconds(350) };
    private readonly DispatcherTimer findTimer = new() { Interval = TimeSpan.FromMilliseconds(125) };
    private readonly DispatcherTimer minimizeTimer = new() { Interval = TimeSpan.FromSeconds(8) };
    private readonly string? startupPath;
    private string? filePath;
    private string? fileVersion;
    private DocumentFormat format;
    private string readingText = "";
    private bool busy;
    private bool dirty;
    private bool closed;
    private bool closing;
    private bool allowClose;
    private bool diskCheckRunning;
    private bool settingActiveHeading;
    private bool previewAllowed;
    private int findRequest;
    private int findOffset;
    private ViewMode mode;
    private FileSystemWatcher? watcher;
    private TextBox? editor;
    private NativeMarkdownReader? nativeReader;
    private double nativeOffset;
    private MarkdownPreview? preview;
    private JsonElement? readerPosition;

    public MainWindow(string? startupPath = null)
    {
        this.startupPath = startupPath;
        InitializeComponent();
        diskTimer.Tick += OnDiskCheck;
        findTimer.Tick += (_, _) => { findTimer.Stop(); Search(0); };
        minimizeTimer.Tick += (_, _) =>
        {
            minimizeTimer.Stop();
            if (WindowState == WindowState.Minimized)
                ReleasePreview();
        };
        RefreshControls();
    }

    private string CurrentText => editor?.Text ?? readingText;

    private async void OnLoaded(object sender, RoutedEventArgs e)
    {
        Loaded -= OnLoaded;
        if (!string.IsNullOrWhiteSpace(startupPath))
            await OpenAsync(startupPath);
    }

    private async void OnOpen(object sender, RoutedEventArgs e) => await OpenAsync();

    private Task OpenAsync(string? path = null) => RunFileActionAsync(async () =>
    {
        if (path is null)
        {
            var dialog = new OpenFileDialog { Filter = FileFilter, CheckFileExists = true };
            if (dialog.ShowDialog(this) != true)
                return;
            path = dialog.FileName;
        }
        path = Path.GetFullPath(path);
        if (!await ConfirmLeaveAsync())
            return;
        var snapshot = await Task.Run(() => DocumentFile.Read(path));
        SetDocument(path, snapshot, ViewMode.Reading);
    });

    private async void OnSave(object sender, RoutedEventArgs e) =>
        await RunFileActionAsync(async () => { if (dirty) await SaveAsync(); });

    private async void OnSaveAs(object sender, RoutedEventArgs e) =>
        await RunFileActionAsync(async () => { await SaveAsync(saveAs: true); });

    private async Task<bool> SaveAsync(bool saveAs = false)
    {
        if (filePath is null)
            return false;
        var target = filePath;
        var expectedVersion = fileVersion;
        if (saveAs)
        {
            var dialog = new SaveFileDialog
            {
                FileName = Path.GetFileName(filePath), InitialDirectory = Path.GetDirectoryName(filePath),
                DefaultExt = Path.GetExtension(filePath), Filter = FileFilter, FilterIndex = 3,
                OverwritePrompt = false, AddExtension = true
            };
            if (dialog.ShowDialog(this) != true)
                return false;
            target = Path.GetFullPath(dialog.FileName);
            if (!SamePath(target, filePath))
            {
                expectedVersion = await Task.Run(() => DocumentFile.ReadVersion(target));
                if (expectedVersion is not null && MessageBox.Show(this, "目标文件已存在，要替换它吗？", "另存为",
                    MessageBoxButton.YesNo, MessageBoxImage.Warning, MessageBoxResult.No) != MessageBoxResult.Yes)
                    return false;
            }
        }

        var text = CurrentText;
        var saveFormat = format;
        var result = await Task.Run(() => DocumentFile.Save(target, text, saveFormat, expectedVersion));
        var pathChanged = !SamePath(target, filePath);
        filePath = target;
        fileVersion = result.Version;
        dirty = false;
        ExternalChangeBar.Visibility = Visibility.Collapsed;
        if (pathChanged)
        {
            WatchDocument();
            ReleasePreview();
            previewAllowed = DocumentFile.IsMarkdown(target) && DocumentFile.CanPreview(text);
            ShowMode(mode);
        }
        SetStatus("已保存");
        if (result.ExternalBackupPath is { } backup)
            MessageBox.Show(this, $"当前内容已保存。请核对保留的原文件副本。\n\n{backup}",
                "已保留原文件副本", MessageBoxButton.OK, MessageBoxImage.Information);
        return true;
    }

    private async Task<bool> ConfirmLeaveAsync()
    {
        if (!dirty)
            return true;
        var answer = MessageBox.Show(this, "要保存当前文档的修改吗？", "未保存的修改",
            MessageBoxButton.YesNoCancel, MessageBoxImage.Warning, MessageBoxResult.Yes);
        return answer == MessageBoxResult.No || answer == MessageBoxResult.Yes && await SaveAsync();
    }

    private async void OnCloseDocument(object sender, RoutedEventArgs e) => await CloseDocumentAsync();

    private Task CloseDocumentAsync() => RunFileActionAsync(async () =>
    {
        if (filePath is not null && await ConfirmLeaveAsync())
            ClearDocument();
    });

    private async void OnReload(object sender, RoutedEventArgs e) => await RunFileActionAsync(async () =>
    {
        if (filePath is not { } path)
            return;
        if (dirty && MessageBox.Show(this, "重新加载将放弃当前未保存的修改。要继续吗？", "重新加载",
            MessageBoxButton.OKCancel, MessageBoxImage.Warning, MessageBoxResult.Cancel) != MessageBoxResult.OK)
            return;
        var snapshot = await Task.Run(() => DocumentFile.Read(path));
        SetDocument(path, snapshot, mode, keepPosition: true);
    });

    private async Task RunFileActionAsync(Func<Task> action)
    {
        if (busy || closed)
            return;
        busy = true;
        RefreshControls();
        try { await action(); }
        catch (Exception error) when (IsFileError(error))
        {
            SetStatus(error.Message);
            MessageBox.Show(this, error.Message, "文件操作未完成", MessageBoxButton.OK, MessageBoxImage.Warning);
        }
        finally
        {
            busy = false;
            RefreshControls();
            QueueDiskCheck();
        }
    }

    private static bool IsFileError(Exception error) => error is IOException or InvalidDataException or
        UnauthorizedAccessException or ArgumentException or NotSupportedException;

    private static bool SamePath(string? first, string? second) => string.Equals(first, second, StringComparison.OrdinalIgnoreCase);

    private void SetDocument(string path, DocumentSnapshot snapshot, ViewMode nextMode, bool keepPosition = false)
    {
        ReleasePreview();
        ReleaseNativeReader();
        ClearEditor();
        if (!keepPosition)
        {
            readerPosition = null;
            nativeOffset = 0;
            HideFind(restoreFocus: false);
        }
        filePath = path;
        fileVersion = snapshot.Version;
        readingText = snapshot.Text;
        format = snapshot.Format;
        dirty = false;
        previewAllowed = DocumentFile.IsMarkdown(path) && DocumentFile.CanPreview(snapshot.Text);
        ExternalChangeBar.Visibility = Visibility.Collapsed;
        WelcomePane.Visibility = Visibility.Collapsed;
        WatchDocument();
        ShowMode(nextMode);
    }

    private void ClearDocument()
    {
        ReleasePreview();
        ReleaseNativeReader();
        ClearEditor();
        filePath = null;
        fileVersion = null;
        readingText = "";
        readerPosition = null;
        nativeOffset = 0;
        dirty = false;
        previewAllowed = false;
        HideFind(restoreFocus: false);
        ExternalChangeBar.Visibility = Visibility.Collapsed;
        WelcomePane.Visibility = Visibility.Visible;
        WatchDocument();
        SetStatus();
    }

    private void OnReading(object sender, RoutedEventArgs e) => ShowMode(ViewMode.Reading);
    private void OnSource(object sender, RoutedEventArgs e) => ShowMode(ViewMode.Source);
    private void OnEdit(object sender, RoutedEventArgs e) => EnterEditor();
    private void OnFullPreview(object sender, RoutedEventArgs e) => ShowMode(ViewMode.FullPreview);

    private void EnterEditor()
    {
        if (filePath is null || busy)
            return;
        ShowMode(ViewMode.Edit);
        editor?.Focus();
    }

    private void ShowMode(ViewMode nextMode, string? notice = null)
    {
        if (filePath is not { } path)
            return;

        var text = CurrentText;
        var markdownFile = DocumentFile.IsMarkdown(path);
        Markdig.Syntax.MarkdownDocument? markdown = null;
        if (nextMode == ViewMode.Reading && nativeReader is null)
        {
            if (markdownFile)
                markdown = LightweightMarkdown.TryParse(text);
            if (markdown is null)
            {
                nextMode = ViewMode.Source;
                if (markdownFile)
                    notice ??= "文档超过轻量排版上限，正在显示完整原文。";
            }
        }
        else if (nextMode == ViewMode.FullPreview)
        {
            previewAllowed = markdownFile && DocumentFile.CanPreview(text);
            if (!previewAllowed)
            {
                nextMode = ViewMode.Source;
                if (markdownFile)
                    notice ??= "文档超过完整排版上限，正在显示原文。";
            }
        }

        mode = nextMode;
        if (mode != ViewMode.FullPreview)
            ReleasePreview();
        if (mode != ViewMode.Reading)
            ReleaseNativeReader();

        switch (mode)
        {
            case ViewMode.Reading:
                readingText = text;
                ClearEditor();
                if (markdown is not null)
                    ShowNativeReader(markdown);
                break;
            case ViewMode.FullPreview:
                readingText = text;
                ClearEditor();
                if (preview is null && WindowState != WindowState.Minimized)
                    StartPreview(path);
                break;
            default:
                if (editor is null)
                {
                    editor = CreateEditor(text);
                    readingText = "";
                }
                break;
        }
        SetStatus(notice);
        RefreshControls();
        Search(0);
    }

    private void ClearEditor()
    {
        if (editor is not { } instance)
            return;
        editor = null;
        instance.TextChanged -= OnEditorChanged;
        instance.IsUndoEnabled = false;
        instance.Clear();
        DocumentHost.Children.Remove(instance);
    }

    private TextBox CreateEditor(string text)
    {
        var template = (DataTemplate)FindResource("EditorTemplate");
        var instance = (TextBox)template.LoadContent();
        instance.Text = text;
        instance.TextWrapping = DocumentFile.CanPreview(text) ? TextWrapping.Wrap : TextWrapping.NoWrap;
        instance.MaxLength = DocumentFile.MaximumBytes;
        instance.UndoLimit = (int)Math.Clamp(4L * 1024 * 1024 / Math.Max(1, text.Length * 2L), 1, 24);
        instance.TextChanged += OnEditorChanged;
        DocumentHost.Children.Add(instance);
        return instance;
    }

    private void OnEditorChanged(object sender, TextChangedEventArgs e)
    {
        if (filePath is null || !ReferenceEquals(sender, editor) || mode != ViewMode.Edit || dirty)
            return;
        dirty = true;
        previewAllowed = DocumentFile.IsMarkdown(filePath);
        SetStatus();
        RefreshControls();
    }

    private void ShowNativeReader(Markdig.Syntax.MarkdownDocument markdown)
    {
        var active = new NativeMarkdownReader(markdown);
        nativeReader = active;
        active.ActiveHeadingChanged += heading =>
        {
            if (ReferenceEquals(nativeReader, active))
                SetActiveHeading(heading);
        };
        active.Status += SetStatus;
        if (nativeOffset > 0)
        {
            var offset = nativeOffset;
            active.Loaded += RestoreOffset;

            void RestoreOffset(object sender, RoutedEventArgs e)
            {
                active.Loaded -= RestoreOffset;
                if (ReferenceEquals(nativeReader, active))
                    active.ScrollToVerticalOffset(offset);
            }
        }
        SetOutline(active.Headings);
        SetActiveHeading(active.Headings.FirstOrDefault());
        DocumentHost.Children.Add(active);
    }

    private void ReleaseNativeReader()
    {
        if (nativeReader is not { } active)
            return;
        nativeOffset = active.VerticalOffset;
        nativeReader = null;
        active.Status -= SetStatus;
        DocumentHost.Children.Remove(active);
        SetOutline(null);
    }

    private void SetOutline(IReadOnlyList<OutlineHeading>? headings)
    {
        OutlineList.ItemsSource = headings;
        OutlinePane.Visibility = headings is { Count: > 0 } ? Visibility.Visible : Visibility.Collapsed;
    }

    private void SetActiveHeading(OutlineHeading? heading)
    {
        settingActiveHeading = true;
        OutlineList.SelectedItem = heading;
        if (heading is not null)
            OutlineList.ScrollIntoView(heading);
        settingActiveHeading = false;
    }

    private void StartPreview(string path)
    {
        var active = new MarkdownPreview(path);
        preview = active;
        PreviewHost.Children.Add(active.View);
        PreviewHost.Visibility = Visibility.Visible;
        PreviewLoading.Visibility = Visibility.Visible;
        active.Message += (type, payload) =>
        {
            if (ReferenceEquals(preview, active))
                HandlePreviewMessage(active, type, payload);
        };
        active.Status += message =>
        {
            if (ReferenceEquals(preview, active))
                SetStatus(message);
        };
        active.Failed += message => Dispatcher.InvokeAsync(() =>
        {
            if (ReferenceEquals(preview, active))
                ShowMode(ViewMode.Reading, message);
        });
        _ = active.StartAsync();
    }

    private void ReleasePreview()
    {
        minimizeTimer.Stop();
        if (preview is not { } active)
            return;
        preview = null;
        PreviewHost.Children.Remove(active.View);
        active.Dispose();
        PreviewHost.Visibility = Visibility.Collapsed;
        PreviewLoading.Visibility = Visibility.Collapsed;
        SetOutline(null);
    }

    private void HandlePreviewMessage(MarkdownPreview active, string type, JsonElement payload)
    {
        switch (type)
        {
            case "ready":
                active.Render(readingText, readerPosition);
                break;
            case "rendered":
                PreviewLoading.Visibility = Visibility.Collapsed;
                Search(0);
                break;
            case "headings":
                SetOutline(payload.EnumerateArray().Select(item => new OutlineHeading(
                    item.GetProperty("title").GetString()!, item.GetProperty("level").GetInt32(), item.GetProperty("id").GetString())).ToArray());
                break;
            case "activeHeading":
                var id = payload.GetString();
                SetActiveHeading(OutlineList.Items.OfType<OutlineHeading>().FirstOrDefault(heading => heading.Anchor == id));
                break;
            case "position":
                readerPosition = payload.Clone();
                break;
            case "found" when payload.GetProperty("request").GetInt32() == findRequest && FindBar.IsVisible:
                var count = payload.GetProperty("count").GetInt32();
                var index = payload.GetProperty("index").GetInt32();
                FindCount.Text = FormatSearchMatch(FindBox.Text, count, index);
                break;
            case "shortcut":
                var command = payload.GetString();
                DispatchFromPreview(active, () => _ = HandleShortcutAsync(command));
                break;
            case "editRequest":
                DispatchFromPreview(active, PromptToEdit);
                break;
        }
    }

    private void PromptToEdit()
    {
        if (!busy && MessageBox.Show(this, "当前是只读模式，要开始编辑吗？", "开始编辑", MessageBoxButton.OKCancel,
                MessageBoxImage.Question, MessageBoxResult.Cancel) == MessageBoxResult.OK)
            EnterEditor();
    }

    private void DispatchFromPreview(MarkdownPreview active, Action action)
    {
        // Modal WPF windows must open after the WebView2 event callback returns.
        Dispatcher.BeginInvoke(() =>
        {
            if (!closed && ReferenceEquals(preview, active))
                action();
        });
    }

    private void OnHeadingSelected(object sender, SelectionChangedEventArgs e)
    {
        if (settingActiveHeading || OutlineList.SelectedItem is not OutlineHeading heading)
            return;
        if (heading.Target is not null)
            nativeReader?.JumpTo(heading);
        else if (heading.Anchor is { } anchor)
            preview?.JumpTo(anchor);
    }

    private void OnFind(object sender, RoutedEventArgs e) => OpenFind();
    private void OnFindNext(object sender, RoutedEventArgs e) => Search(1);
    private void OnFindPrevious(object sender, RoutedEventArgs e) => Search(-1);
    private void OnCloseFind(object sender, RoutedEventArgs e) => HideFind();

    private static string FormatSearchMatch(string query, int count, int index) =>
        query.Length == 0 ? "" : count == 0 ? "无匹配" : $"第 {index + 1} 处 / 共 {count} 处";

    private void OpenFind()
    {
        if (filePath is null)
            return;
        FindBar.Visibility = Visibility.Visible;
        FindBox.Focus();
        FindBox.SelectAll();
    }

    private void HideFind(bool restoreFocus = true)
    {
        FindBar.Visibility = Visibility.Collapsed;
        FindBox.Clear();
        findTimer.Stop();
        findOffset = 0;
        FindCount.Text = "";
        preview?.Find("", ++findRequest, 0);
        nativeReader?.Find("", 0);
        if (restoreFocus)
        {
            if (preview is { Rendered: true } active)
                active.View.Focus();
            else if (nativeReader is not null)
                nativeReader.Focus();
            else
                editor?.Focus();
        }
    }

    private void OnFindTextChanged(object sender, TextChangedEventArgs e)
    {
        if (!IsLoaded || !FindBar.IsVisible)
            return;
        findRequest++;
        findOffset = 0;
        FindCount.Text = "";
        findTimer.Stop();
        findTimer.Start();
    }

    private void Search(int direction)
    {
        if (!FindBar.IsVisible || filePath is null)
            return;
        findTimer.Stop();
        var query = FindBox.Text;
        if (preview is { Rendered: true } active)
        {
            findOffset += direction;
            active.Find(query, ++findRequest, findOffset);
            return;
        }
        if (nativeReader is { } reader)
        {
            var (count, matchIndex) = reader.Find(query, direction);
            FindCount.Text = FormatSearchMatch(query, count, matchIndex);
            return;
        }
        if (editor is not { } textBox || query.Length == 0)
        {
            FindCount.Text = "";
            return;
        }

        var text = textBox.Text;
        var start = Math.Min(text.Length, textBox.SelectionStart + (direction > 0 ? textBox.SelectionLength : 0));
        var index = direction < 0
            ? text.AsSpan(0, start).LastIndexOf(query.AsSpan(), StringComparison.OrdinalIgnoreCase)
            : text.IndexOf(query, start, StringComparison.OrdinalIgnoreCase);
        if (index < 0)
            index = direction < 0 ? text.LastIndexOf(query, StringComparison.OrdinalIgnoreCase) : text.IndexOf(query, StringComparison.OrdinalIgnoreCase);
        FindCount.Text = index < 0 ? "无匹配" : "已定位匹配项";
        if (index < 0)
            return;
        textBox.Select(index, query.Length);
        var line = textBox.GetLineIndexFromCharacterIndex(index);
        if (line >= 0)
            textBox.ScrollToLine(line);
    }

    private async void OnPreviewKeyDown(object sender, KeyEventArgs e)
    {
        var modifiers = Keyboard.Modifiers;
        var shift = modifiers.HasFlag(ModifierKeys.Shift);
        string? command = null;
        if (e.Key == Key.F3 && modifiers is ModifierKeys.None or ModifierKeys.Shift)
            command = shift ? "previous" : "next";
        else if (e.Key == Key.Escape && FindBar.IsVisible)
            command = "escape";
        else if (e.Key == Key.Enter && FindBox.IsKeyboardFocused)
            command = shift ? "previous" : "next";
        else if (e.Key == Key.Enter && modifiers == ModifierKeys.None && nativeReader?.IsKeyboardFocused == true)
            command = "editRequest";
        else if (modifiers is ModifierKeys.Control or (ModifierKeys.Control | ModifierKeys.Shift))
            command = e.Key switch
            {
                Key.O => "open", Key.S => shift ? "saveAs" : "save", Key.W => "close",
                Key.F => "find", Key.E => "edit", _ => null
            };
        if (command is null)
            return;
        e.Handled = true;
        if (!e.IsRepeat || command is "previous" or "next")
            await HandleShortcutAsync(command);
    }

    private async Task HandleShortcutAsync(string? command)
    {
        if (busy)
            return;
        switch (command)
        {
            case "open": await OpenAsync(); break;
            case "save": if (dirty) await RunFileActionAsync(async () => { await SaveAsync(); }); break;
            case "saveAs": await RunFileActionAsync(async () => { await SaveAsync(saveAs: true); }); break;
            case "close": await CloseDocumentAsync(); break;
            case "edit": EnterEditor(); break;
            case "editRequest": PromptToEdit(); break;
            case "find": OpenFind(); break;
            case "escape" when FindBar.IsVisible: HideFind(); break;
            case "previous": Search(-1); break;
            case "next": Search(1); break;
        }
    }

    private void OnDragOver(object sender, DragEventArgs e)
    {
        if (!e.Data.GetDataPresent(DataFormats.FileDrop))
            return;
        e.Effects = busy ? DragDropEffects.None : DragDropEffects.Copy;
        e.Handled = true;
    }

    private async void OnDrop(object sender, DragEventArgs e)
    {
        if (!e.Data.GetDataPresent(DataFormats.FileDrop))
            return;
        e.Handled = true;
        if (!busy && e.Data.GetData(DataFormats.FileDrop) is string[] { Length: 1 } paths)
            await OpenAsync(paths[0]);
        else if (!busy)
            SetStatus("请每次拖入一份文档。");
    }

    private void WatchDocument()
    {
        watcher?.Dispose();
        watcher = null;
        diskTimer.Stop();
        if (filePath is not { } path)
            return;
        try
        {
            watcher = new FileSystemWatcher(Path.GetDirectoryName(path)!, Path.GetFileName(path))
            {
                NotifyFilter = NotifyFilters.FileName | NotifyFilters.LastWrite | NotifyFilters.Size
            };
            watcher.Changed += (source, _) => OnWatcherEvent(source);
            watcher.Created += (source, _) => OnWatcherEvent(source);
            watcher.Deleted += (source, _) => OnWatcherEvent(source);
            watcher.Renamed += (source, _) => OnWatcherEvent(source);
            watcher.Error += (source, _) => OnWatcherEvent(source);
            watcher.EnableRaisingEvents = true;
        }
        catch (Exception error) when (IsFileError(error))
        {
            watcher?.Dispose();
            watcher = null;
        }
    }

    private void OnWatcherEvent(object source) => Dispatcher.BeginInvoke(() =>
    {
        if (ReferenceEquals(source, watcher))
            QueueDiskCheck();
    });

    private void OnActivated(object? sender, EventArgs e) => QueueDiskCheck();

    private void OnWindowStateChanged(object? sender, EventArgs e)
    {
        if (WindowState == WindowState.Minimized)
        {
            if (preview is not null)
                minimizeTimer.Start();
            return;
        }
        minimizeTimer.Stop();
        if (mode == ViewMode.FullPreview && filePath is { } path && preview is null)
            StartPreview(path);
    }

    private void QueueDiskCheck()
    {
        if (closed || filePath is null)
            return;
        diskTimer.Stop();
        diskTimer.Start();
    }

    private async void OnDiskCheck(object? sender, EventArgs e)
    {
        diskTimer.Stop();
        if (filePath is not { } path || closed || busy)
            return;
        if (diskCheckRunning)
        {
            QueueDiskCheck();
            return;
        }
        var expectedVersion = fileVersion;
        diskCheckRunning = true;
        try
        {
            string? notice;
            try
            {
                var actual = await Task.Run(() => DocumentFile.ReadVersion(path));
                notice = actual == expectedVersion ? null : actual is null ? "磁盘文件已被移动或删除，可将当前内容另存为。"
                    : "磁盘文件已被其他程序修改。";
            }
            catch (Exception error) when (IsFileError(error))
            {
                notice = "暂时无法读取磁盘文件。请确认文件仍可访问后重新加载。";
            }
            if (!closed && !busy && SamePath(path, filePath) && expectedVersion == fileVersion)
            {
                ExternalChangeText.Text = notice ?? "";
                ExternalChangeBar.Visibility = notice is null ? Visibility.Collapsed : Visibility.Visible;
            }
        }
        finally { diskCheckRunning = false; }
    }

    private void SetStatus(string? notice = null)
    {
        StatusText.Text = notice ?? (filePath is null ? "尚未打开文档" : dirty ? "未保存" : "已打开");
        StatusText.ToolTip = filePath;
    }

    private void RefreshControls()
    {
        var hasDocument = filePath is not null;
        var available = hasDocument && !busy;
        var markdownFile = filePath is not null && DocumentFile.IsMarkdown(filePath);
        OpenButton.IsEnabled = WelcomeOpenButton.IsEnabled = !busy;
        SaveButton.IsEnabled = available && dirty;
        SaveAsButton.IsEnabled = CloseButton.IsEnabled = FindButton.IsEnabled = ReloadButton.IsEnabled = available;
        SourceButton.IsEnabled = EditButton.IsEnabled = available;
        ReadingButton.IsEnabled = available && markdownFile;
        FullPreviewButton.IsEnabled = available && (previewAllowed || mode == ViewMode.Edit && markdownFile);
        ReadingButton.IsChecked = hasDocument && mode == ViewMode.Reading;
        SourceButton.IsChecked = hasDocument && mode == ViewMode.Source;
        EditButton.IsChecked = hasDocument && mode == ViewMode.Edit;
        FullPreviewButton.IsChecked = hasDocument && mode == ViewMode.FullPreview;
        if (editor is { } textBox)
        {
            textBox.IsReadOnly = !available || mode != ViewMode.Edit;
            if (available && mode == ViewMode.Edit && !textBox.IsUndoEnabled)
                textBox.IsUndoEnabled = true;
        }
        Title = hasDocument ? $"{Path.GetFileName(filePath)}{(dirty ? " *" : "")} — EasyMarkdown" : "EasyMarkdown";
        var encoding = format.Encoding switch
        {
            TextEncoding.Utf8Bom => "UTF-8 BOM", TextEncoding.Utf16LittleEndian => "UTF-16 LE",
            TextEncoding.Utf16BigEndian => "UTF-16 BE", _ => "UTF-8"
        };
        var newline = format.LineEnding switch { "\r\n" => "  ·  CRLF", "\n" => "  ·  LF", "\r" => "  ·  CR", _ => "" };
        EncodingText.Text = hasDocument ? encoding + newline : "";
    }

    private void OnClosing(object? sender, CancelEventArgs e)
    {
        if (allowClose || !busy && !dirty)
            return;
        e.Cancel = true;
        if (busy || closing)
            return;
        closing = true;
        Dispatcher.BeginInvoke(async () =>
        {
            await RunFileActionAsync(async () => { allowClose = await ConfirmLeaveAsync(); });
            closing = false;
            if (allowClose)
                Close();
        });
    }

    private void OnClosed(object? sender, EventArgs e)
    {
        closed = true;
        diskTimer.Stop();
        findTimer.Stop();
        watcher?.Dispose();
        watcher = null;
        ReleasePreview();
        ReleaseNativeReader();
        ClearEditor();
    }
}
