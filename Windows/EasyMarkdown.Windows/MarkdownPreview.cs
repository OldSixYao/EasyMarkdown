using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Threading;
using Microsoft.Web.WebView2.Core;
using Microsoft.Web.WebView2.Wpf;

namespace EasyMarkdown.Windows;

internal sealed class MarkdownPreview : IDisposable
{
    private const string ReaderHost = "reader.easymarkdown.invalid";
    private const string ReaderUrl = $"https://{ReaderHost}/reader.html";
    private static readonly HashSet<string> ReaderPaths = new(StringComparer.Ordinal)
    {
        "/reader.html", "/reader.css", "/marked.js", "/purify.js", "/highlight.js", "/reader-search.js",
        "/reader-images.js", "/windows-reader.js", "/reader.js"
    };
    private static readonly JsonSerializerOptions JsonOptions = new(JsonSerializerDefaults.Web)
    {
        // This JSON is delivered as a message, never evaluated as script.
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping
    };

    private readonly string documentPath;
    private readonly PreviewImages images;
    private readonly WebView2 webView;
    private readonly DispatcherTimer startupTimer = new() { Interval = TimeSpan.FromSeconds(15) };
    private bool disposed;
    private bool ready;

    public FrameworkElement View => webView;
    public bool Rendered { get; private set; }
    public event Action<string, JsonElement>? Message;
    public event Action<string>? Failed;
    public event Action<string>? Status;

    public MarkdownPreview(string documentPath)
    {
        this.documentPath = documentPath;
        images = new PreviewImages(Path.GetDirectoryName(documentPath)!);
        webView = new WebView2 { Visibility = Visibility.Hidden, AllowExternalDrop = false };
        startupTimer.Tick += (_, _) => Fail("完整排版启动超时。可点击“完整排版”重试。");
        AutomationProperties.SetName(webView, "文档排版预览");
    }

    public async Task StartAsync()
    {
        startupTimer.Start();
        try
        {
            var directory = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "EasyMarkdown", "WebView2");
            var assets = Path.Combine(AppContext.BaseDirectory, "Reader");
            if (!File.Exists(Path.Combine(assets, "reader.html")))
            {
                Fail("找不到离线预览资源。请解压完整应用包后重试。");
                return;
            }

            webView.CreationProperties = new CoreWebView2CreationProperties { UserDataFolder = directory };
            await webView.EnsureCoreWebView2Async();
            if (disposed)
                return;

            var core = webView.CoreWebView2;
            core.Settings.AreBrowserAcceleratorKeysEnabled = false;
            core.Settings.AreDefaultContextMenusEnabled = false;
            core.Settings.AreDevToolsEnabled = false;
            core.Settings.AreHostObjectsAllowed = false;
            core.Settings.IsGeneralAutofillEnabled = false;
            core.Settings.IsPasswordAutosaveEnabled = false;
            core.Settings.IsStatusBarEnabled = false;
            core.Settings.IsZoomControlEnabled = false;
            core.SetVirtualHostNameToFolderMapping(ReaderHost, assets, CoreWebView2HostResourceAccessKind.Deny);
            core.AddWebResourceRequestedFilter("*", CoreWebView2WebResourceContext.All, CoreWebView2WebResourceRequestSourceKinds.All);
            core.WebResourceRequested += OnWebResourceRequested;
            core.WebMessageReceived += OnWebMessageReceived;
            core.NavigationStarting += (_, e) => e.Cancel = e.Uri != ReaderUrl;
            core.FrameNavigationStarting += (_, e) => e.Cancel = true;
            core.NewWindowRequested += (_, e) => e.Handled = true;
            core.DownloadStarting += (_, e) => e.Cancel = true;
            core.PermissionRequested += (_, e) => e.State = CoreWebView2PermissionState.Deny;
            core.NavigationCompleted += (_, e) =>
            {
                if (!ready && !e.IsSuccess)
                    Fail("离线排版页面无法加载。");
            };
            core.ProcessFailed += (_, e) =>
            {
                if (e.ProcessFailedKind is CoreWebView2ProcessFailedKind.BrowserProcessExited or
                    CoreWebView2ProcessFailedKind.RenderProcessExited or CoreWebView2ProcessFailedKind.RenderProcessUnresponsive)
                    Fail("排版进程已退出。可点击“完整排版”重试。");
            };
            core.Navigate(ReaderUrl);
        }
        catch (WebView2RuntimeNotFoundException)
        {
            Fail("安装 WebView2 运行时后即可使用完整排版。");
        }
        catch (OperationCanceledException)
        {
            Fail("排版预览初始化已结束。");
        }
        catch (Exception error) when (error is COMException or InvalidOperationException or IOException or UnauthorizedAccessException)
        {
            Fail($"排版预览无法启动。{error.Message}");
        }
    }

    public void Render(string text, JsonElement? position) =>
        Post("render", new { text, baseUrl = new Uri(documentPath).AbsoluteUri, position });

    public void Find(string query, int request, int offset) => Post("find", new { query, request, offset });

    public void JumpTo(string id) => Post("heading", id);

    private void Post(string type, object payload)
    {
        if (disposed || !ready)
            return;
        try
        {
            webView.CoreWebView2.PostWebMessageAsJson(JsonSerializer.Serialize(new { type, payload }, JsonOptions));
        }
        catch (Exception error) when (error is COMException or InvalidOperationException)
        {
            Fail("与排版进程的连接已中断。");
        }
    }

    private void OnWebResourceRequested(object? sender, CoreWebView2WebResourceRequestedEventArgs e)
    {
        if (disposed)
            return;
        var environment = webView.CoreWebView2.Environment;
        if (Uri.TryCreate(e.Request.Uri, UriKind.Absolute, out var uri) && uri.Scheme == Uri.UriSchemeHttps && uri.IsDefaultPort)
        {
            if (uri.Host == ReaderHost && ReaderPaths.Contains(uri.AbsolutePath))
                return;
            if (e.ResourceContext == CoreWebView2WebResourceContext.Image && images.TryGet(uri, out var bytes))
            {
                e.Response = environment.CreateWebResourceResponse(new MemoryStream(bytes, writable: false), 200, "OK",
                    $"Content-Type: image/png\r\nContent-Length: {bytes.Length}\r\nCache-Control: no-store\r\nX-Content-Type-Options: nosniff");
                return;
            }
        }
        e.Response = environment.CreateWebResourceResponse(null, 403, "Forbidden", "Cache-Control: no-store");
    }

    private async void OnWebMessageReceived(object? sender, CoreWebView2WebMessageReceivedEventArgs e)
    {
        if (disposed || e.Source != ReaderUrl)
            return;

        try
        {
            var json = e.WebMessageAsJson;
            if (json.Length > 4 * 1024 * 1024)
                return;
            using var document = JsonDocument.Parse(json);
            var type = document.RootElement.GetProperty("type").GetString();
            var payload = document.RootElement.GetProperty("payload");
            switch (type)
            {
                case "ready" when !ready:
                    ready = true;
                    Message?.Invoke(type, payload);
                    break;
                case "rendered" when ready:
                    Rendered = true;
                    startupTimer.Stop();
                    webView.Visibility = Visibility.Visible;
                    Message?.Invoke(type, payload);
                    break;
                case "renderFailed":
                    Fail("完整排版失败。");
                    break;
                case "copyCode":
                    CopyCode(payload);
                    break;
                case "link":
                    OpenWebLink(payload.GetString());
                    break;
                case "openImage":
                    await OpenImageAsync(payload.GetString());
                    break;
                case "imageRequest":
                    var request = payload.GetProperty("request").GetString();
                    var result = await images.RequestAsync(request, payload.GetProperty("source").GetString());
                    if (result is not null)
                        Post("image", new { request, result });
                    break;
                case "imageRelease":
                    if (payload.GetString() is { } imageRequest)
                        images.Release(imageRequest);
                    break;
                case "headings" or "activeHeading" or "position" or "found" or "shortcut" or "editRequest":
                    Message?.Invoke(type, payload);
                    break;
            }
        }
        catch (Exception error) when (error is JsonException or KeyNotFoundException or FormatException or InvalidOperationException)
        {
            // Ignore malformed messages and completions from a disposed browser.
        }
    }

    private void CopyCode(JsonElement payload)
    {
        var request = payload.GetProperty("request").GetInt32();
        var text = payload.GetProperty("text").GetString();
        var success = false;
        if (!string.IsNullOrEmpty(text))
        {
            try
            {
                Clipboard.SetText(text);
                success = true;
            }
            catch (ExternalException) { }
        }
        Post("copy", new { request, success });
    }

    private async Task OpenImageAsync(string? source)
    {
        if (OpenWebLink(source))
            return;
        var path = await Task.Run(() => images.ResolveLocalPath(source));
        if (disposed)
            return;
        if (path is null)
            Status?.Invoke("可在文档所在目录内打开受支持的本地位图。");
        else
            OpenInSystem(path);
    }

    private bool OpenWebLink(string? source)
    {
        if (!Uri.TryCreate(source, UriKind.Absolute, out var uri) || uri.Scheme is not ("http" or "https"))
            return false;
        OpenInSystem(uri.AbsoluteUri);
        return true;
    }

    private void OpenInSystem(string target)
    {
        try { Process.Start(new ProcessStartInfo(target) { UseShellExecute = true })?.Dispose(); }
        catch (System.ComponentModel.Win32Exception) { Status?.Invoke("系统无法打开该链接或图片。"); }
    }

    private void Fail(string reason)
    {
        if (disposed)
            return;
        startupTimer.Stop();
        Failed?.Invoke(reason);
    }

    public void Dispose()
    {
        if (disposed)
            return;
        disposed = true;
        startupTimer.Stop();
        images.Dispose();
        if (webView.CoreWebView2 is { } core)
        {
            core.WebResourceRequested -= OnWebResourceRequested;
            core.WebMessageReceived -= OnWebMessageReceived;
        }
        webView.Dispose();
    }
}
