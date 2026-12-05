using System.Security.Cryptography;
using System.Text;

namespace EasyMarkdown.Core;

public enum TextEncoding { Utf8, Utf8Bom, Utf16LittleEndian, Utf16BigEndian }
public readonly record struct DocumentFormat(TextEncoding Encoding, string? LineEnding);
public sealed record DocumentSnapshot(string Text, DocumentFormat Format, string Version);
public sealed record DocumentSaveResult(string Version, string? ExternalBackupPath);
public sealed class DocumentChangedException(string message) : IOException(message);

public static class DocumentFile
{
    public const int MaximumBytes = 8 * 1024 * 1024;
    public const int MaximumPreviewCharacters = 500_000;
    public const int MaximumPreviewLines = 12_000;

    public static bool IsMarkdown(string path) =>
        Path.GetExtension(path).ToLowerInvariant() is ".md" or ".markdown" or ".mdown" or ".mkd";

    public static bool CanPreview(string text)
    {
        if (text.Length > MaximumPreviewCharacters)
            return false;

        var lines = 1;
        for (var index = 0; index < text.Length; index++)
        {
            if (text[index] is not ('\r' or '\n'))
                continue;
            if (++lines > MaximumPreviewLines)
                return false;
            if (text[index] == '\r' && index + 1 < text.Length && text[index + 1] == '\n')
                index++;
        }
        return true;
    }

    public static DocumentSnapshot Read(string path)
    {
        using var stream = OpenForRead(path);
        var bytes = GC.AllocateUninitializedArray<byte>(CheckedLength(stream.Length));
        stream.ReadExactly(bytes);
        if (stream.ReadByte() != -1)
            throw new IOException("读取期间文件大小发生变化，请重新打开。");

        var encoding = DetectEncoding(bytes);
        var codec = GetEncoding(encoding);
        string text;
        try
        {
            text = codec.GetString(bytes.AsSpan(codec.Preamble.Length));
        }
        catch (DecoderFallbackException error)
        {
            throw new InvalidDataException("文件需要使用 UTF-8 或带字节序标记的 UTF-16 编码。", error);
        }

        ValidateText(text);
        return new DocumentSnapshot(text, new DocumentFormat(encoding, ConsistentLineEnding(text)), Hash(bytes));
    }

    public static string? ReadVersion(string path)
    {
        try
        {
            using var stream = OpenForRead(path);
            return ReadVersion(stream);
        }
        catch (Exception error) when (error is FileNotFoundException or DirectoryNotFoundException)
        {
            return null;
        }
    }

    public static DocumentSaveResult Save(string path, string text, DocumentFormat format, string? expectedVersion)
    {
        ValidateText(text);
        var output = format.LineEnding is { } newline ? WithLineEnding(text, newline) : text;
        var codec = GetEncoding(format.Encoding);
        var preamble = codec.Preamble;
        var bytes = GC.AllocateUninitializedArray<byte>(CheckedLength((long)codec.GetByteCount(output) + preamble.Length));
        preamble.CopyTo(bytes);
        codec.GetBytes(output.AsSpan(), bytes.AsSpan(preamble.Length));
        var version = Hash(bytes);
        path = Path.GetFullPath(path);
        var directory = Path.GetDirectoryName(path)!;
        var token = Guid.NewGuid().ToString("N");
        var temporary = Path.Combine(directory, $".easymarkdown-{token}.tmp");
        var backup = Path.Combine(directory, $"easymarkdown-{token}.bak");

        try
        {
            using (var stream = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                stream.Write(bytes);
                stream.Flush(flushToDisk: true);
            }

            if (expectedVersion is null)
            {
                try
                {
                    File.Move(temporary, path);
                }
                catch (IOException) when (File.Exists(path))
                {
                    throw new DocumentChangedException("目标文件已由其他程序创建，请选择另一个文件名。");
                }
                return new DocumentSaveResult(version, null);
            }

            // Close the read handle before replacing the file. Retain the displaced
            // bytes to catch writes that occur after the version check.
            string currentVersion;
            using (var existing = OpenForReplacement(path))
                currentVersion = ReadVersion(existing);
            if (currentVersion != expectedVersion)
                throw new DocumentChangedException("磁盘上的文件已变化。请重新加载，或将当前内容另存为。");
            if (version == expectedVersion)
                return new DocumentSaveResult(version, null);

            try
            {
                File.Replace(temporary, path, backup);
            }
            catch (Exception error) when (IsFileError(error) && File.Exists(backup))
            {
                throw new IOException($"保存未完成。原有文件已保留在 {backup}。", error);
            }

            try
            {
                if (ReadVersion(backup) == expectedVersion)
                {
                    File.Delete(backup);
                    return new DocumentSaveResult(version, null);
                }
            }
            catch (Exception error) when (IsFileError(error))
            {
                // Leave the displaced version in place when it cannot be verified or removed.
            }
            return new DocumentSaveResult(version, backup);
        }
        finally
        {
            try { File.Delete(temporary); }
            catch (Exception error) when (IsFileError(error)) { }
        }
    }

    private static string Hash(ReadOnlySpan<byte> bytes) => Convert.ToHexString(SHA256.HashData(bytes));

    private static string ReadVersion(FileStream stream)
    {
        CheckedLength(stream.Length);
        return Convert.ToHexString(SHA256.HashData(stream));
    }

    private static int CheckedLength(long length) => length <= MaximumBytes ? (int)length
        : throw new InvalidDataException("当前版本支持不超过 8 MiB 的文本文件。");

    private static FileStream OpenForRead(string path) =>
        new(path, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete);

    private static FileStream OpenForReplacement(string path)
    {
        try { return OpenForRead(path); }
        catch (Exception error) when (error is FileNotFoundException or DirectoryNotFoundException)
        {
            throw new DocumentChangedException("文件已被移动或删除。请将当前内容另存为。");
        }
    }

    private static bool IsFileError(Exception error) => error is IOException or InvalidDataException or UnauthorizedAccessException;

    private static void ValidateText(string text)
    {
        if (text.Contains('\0'))
            throw new InvalidDataException("文件包含空字符，无法作为文本编辑。");
    }

    private static TextEncoding DetectEncoding(ReadOnlySpan<byte> bytes)
    {
        if (bytes.StartsWith(new UTF8Encoding(true).Preamble))
            return TextEncoding.Utf8Bom;
        if (bytes.StartsWith(new UnicodeEncoding(false, true).Preamble))
            return TextEncoding.Utf16LittleEndian;
        if (bytes.StartsWith(new UnicodeEncoding(true, true).Preamble))
            return TextEncoding.Utf16BigEndian;
        return TextEncoding.Utf8;
    }

    private static Encoding GetEncoding(TextEncoding encoding) => encoding switch
    {
        TextEncoding.Utf8Bom => new UTF8Encoding(true, true),
        TextEncoding.Utf16LittleEndian => new UnicodeEncoding(false, true, true),
        TextEncoding.Utf16BigEndian => new UnicodeEncoding(true, true, true),
        _ => new UTF8Encoding(false, true)
    };

    private static string? ConsistentLineEnding(string text)
    {
        string? first = null;
        for (var index = 0; index < text.Length; index++)
        {
            string newline;
            switch (text[index])
            {
                case '\r' when index + 1 < text.Length && text[index + 1] == '\n':
                    index++;
                    newline = "\r\n";
                    break;
                case '\r': newline = "\r"; break;
                case '\n': newline = "\n"; break;
                default: continue;
            }
            first ??= newline;
            if (first != newline)
                return null;
        }
        return first;
    }

    private static string WithLineEnding(string text, string ending)
    {
        if (ConsistentLineEnding(text) == ending)
            return text;
        var lf = text.Replace("\r\n", "\n", StringComparison.Ordinal).Replace('\r', '\n');
        return ending == "\n" ? lf : lf.Replace("\n", ending, StringComparison.Ordinal);
    }
}
