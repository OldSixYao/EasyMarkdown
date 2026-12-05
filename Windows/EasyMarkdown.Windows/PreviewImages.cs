using System.IO;
using System.Windows.Media.Imaging;

namespace EasyMarkdown.Windows;

internal sealed class PreviewImages(string documentDirectory) : IDisposable
{
    private const string Host = "images.easymarkdown.invalid";
    private const int MaximumSourceBytes = 8 * 1024 * 1024;
    private const int MaximumSourcePixels = 12_000_000;
    private const int MaximumSourceEdge = 16_384;
    private const int MaximumPreviewEdge = 1280;
    private const int MaximumImages = 6;
    private const long MaximumCacheCost = 16 * 1024 * 1024;
    private static readonly SemaphoreSlim DecodeSlot = new(1);

    private readonly string route = "/" + Guid.NewGuid().ToString("N") + "/";
    private readonly Dictionary<string, Thumbnail> loaded = new(StringComparer.Ordinal);
    private readonly Dictionary<string, CancellationTokenSource> pending = new(StringComparer.Ordinal);
    private long cachedCost;
    private bool disposed;

    internal sealed record Result(string? Url = null, int Width = 0, int Height = 0, string? Error = null);

    private sealed record Thumbnail(byte[] Bytes, int Width, int Height, int OriginalWidth, int OriginalHeight)
    {
        public long Cost => Bytes.Length + (long)Width * Height * 4;
    }

    public async Task<Result?> RequestAsync(string? request, string? source)
    {
        if (disposed || string.IsNullOrEmpty(request) || request.Length > 12 ||
            request.Any(character => !char.IsAsciiDigit(character)) || pending.ContainsKey(request) || loaded.ContainsKey(request))
            return null;
        if (pending.Count + loaded.Count >= MaximumImages)
            return new Result(Error: "budget");

        using var cancellation = new CancellationTokenSource();
        pending.Add(request, cancellation);
        try
        {
            await DecodeSlot.WaitAsync(cancellation.Token);
            Thumbnail? thumbnail;
            try
            {
                thumbnail = await Task.Run(() =>
                {
                    var path = ResolveLocalPath(source);
                    return path is null ? null : Decode(path, cancellation.Token);
                }, cancellation.Token);
            }
            finally
            {
                DecodeSlot.Release();
            }
            if (cancellation.IsCancellationRequested || disposed)
                return null;
            if (thumbnail is null)
                return new Result(Error: "unavailable");
            if (cachedCost + thumbnail.Cost > MaximumCacheCost)
                return new Result(Error: "budget");

            loaded.Add(request, thumbnail);
            cachedCost += thumbnail.Cost;
            return new Result($"https://{Host}{route}{request}.png", thumbnail.OriginalWidth, thumbnail.OriginalHeight);
        }
        catch (OperationCanceledException)
        {
            return null;
        }
        catch (Exception error) when (IsImageError(error))
        {
            return cancellation.IsCancellationRequested ? null : new Result(Error: "unavailable");
        }
        finally
        {
            if (pending.TryGetValue(request, out var current) && current == cancellation)
                pending.Remove(request);
        }
    }

    public void Release(string request)
    {
        if (pending.Remove(request, out var cancellation))
            cancellation.Cancel();
        if (loaded.Remove(request, out var thumbnail))
            cachedCost -= thumbnail.Cost;
    }

    public bool TryGet(Uri uri, out byte[] bytes)
    {
        var path = uri.AbsolutePath;
        if (!disposed && uri.Host == Host && path.StartsWith(route, StringComparison.Ordinal) &&
            path.EndsWith(".png", StringComparison.Ordinal) && loaded.TryGetValue(path[route.Length..^4], out var thumbnail))
        {
            bytes = thumbnail.Bytes;
            return true;
        }
        bytes = [];
        return false;
    }

    public string? ResolveLocalPath(string? source)
    {
        if (!Uri.TryCreate(source, UriKind.Absolute, out var uri) || !uri.IsFile || uri.IsUnc || !uri.IsLoopback)
            return null;
        try
        {
            var path = Path.GetFullPath(uri.LocalPath);
            if (Path.GetExtension(path).ToLowerInvariant() is not (".png" or ".jpg" or ".jpeg" or ".gif" or ".bmp"))
                return null;

            var relative = Path.GetRelativePath(documentDirectory, path);
            if (Path.IsPathRooted(relative) || relative.Contains(':') || relative == ".." ||
                relative.StartsWith(".." + Path.DirectorySeparatorChar, StringComparison.Ordinal))
                return null;

            var current = documentDirectory;
            var attributes = FileAttributes.Directory;
            foreach (var part in relative.Split(Path.DirectorySeparatorChar))
            {
                if (part.Length == 0 || part.EndsWith('.') || part.EndsWith(' '))
                    return null;
                current = Path.Combine(current, part);
                attributes = File.GetAttributes(current);
                if (attributes.HasFlag(FileAttributes.ReparsePoint))
                    return null;
            }
            return attributes.HasFlag(FileAttributes.Directory) ? null : current;
        }
        catch (Exception error) when (IsImageError(error))
        {
            return null;
        }
    }

    private static Thumbnail? Decode(string path, CancellationToken cancellation)
    {
        using var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete);
        if (stream.Length is 0 or > MaximumSourceBytes)
            return null;
        var decoder = BitmapDecoder.Create(stream, BitmapCreateOptions.DelayCreation | BitmapCreateOptions.IgnoreColorProfile,
            BitmapCacheOption.None);
        if (decoder is not (PngBitmapDecoder or JpegBitmapDecoder or GifBitmapDecoder or BmpBitmapDecoder) ||
            decoder.Frames.Count is 0 or > 100)
            return null;
        var first = decoder.Frames[0];
        var width = first.PixelWidth;
        var height = first.PixelHeight;
        if (width is <= 0 or > MaximumSourceEdge || height is <= 0 or > MaximumSourceEdge || (long)width * height > MaximumSourcePixels)
            return null;

        cancellation.ThrowIfCancellationRequested();
        stream.Position = 0;
        var image = new BitmapImage();
        image.BeginInit();
        image.StreamSource = stream;
        image.CacheOption = BitmapCacheOption.OnLoad;
        image.CreateOptions = BitmapCreateOptions.IgnoreColorProfile;
        if (width >= height && width > MaximumPreviewEdge)
            image.DecodePixelWidth = MaximumPreviewEdge;
        else if (height > MaximumPreviewEdge)
            image.DecodePixelHeight = MaximumPreviewEdge;
        image.EndInit();

        cancellation.ThrowIfCancellationRequested();
        var png = new PngBitmapEncoder();
        png.Frames.Add(BitmapFrame.Create(image));
        using var output = new MemoryStream();
        png.Save(output);
        return new Thumbnail(output.ToArray(), image.PixelWidth, image.PixelHeight, width, height);
    }

    private static bool IsImageError(Exception error) => error is IOException or UnauthorizedAccessException or
        ArgumentException or FormatException or NotSupportedException or InvalidOperationException or System.Runtime.InteropServices.COMException;

    public void Dispose()
    {
        disposed = true;
        foreach (var cancellation in pending.Values)
            cancellation.Cancel();
        pending.Clear();
        loaded.Clear();
        cachedCost = 0;
    }
}
