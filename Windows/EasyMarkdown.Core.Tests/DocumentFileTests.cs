using System.Text;
using Xunit;

namespace EasyMarkdown.Core.Tests;

public sealed class DocumentFileTests : IDisposable
{
    private readonly string directory = Directory.CreateTempSubdirectory("easymarkdown-test-").FullName;

    [Theory]
    [InlineData("utf8", "\n")]
    [InlineData("utf8-bom", "\r\n")]
    [InlineData("utf16-le", "\r\n")]
    [InlineData("utf16-be", "\r")]
    public void SavePreservesEncodingAndConsistentLineEndings(string encodingName, string newline)
    {
        Encoding encoding = encodingName switch
        {
            "utf8-bom" => new UTF8Encoding(true),
            "utf16-le" => new UnicodeEncoding(false, true),
            "utf16-be" => new UnicodeEncoding(true, true),
            _ => new UTF8Encoding(false)
        };
        var path = Path.Combine(directory, "文档.md");
        File.WriteAllBytes(path, [.. encoding.GetPreamble(), .. encoding.GetBytes($"甲{newline}乙{newline}")]);

        var original = DocumentFile.Read(path);
        Assert.Equal($"甲{newline}乙{newline}", original.Text);
        var saved = DocumentFile.Save(path, "甲🙂\r\n已编辑\n末尾\r\n", original.Format, original.Version);

        var expected = encoding.GetPreamble().Concat(encoding.GetBytes($"甲🙂{newline}已编辑{newline}末尾{newline}"));
        Assert.Equal(expected, File.ReadAllBytes(path));
        Assert.Equal(saved.Version, DocumentFile.ReadVersion(path));
        Assert.Null(saved.ExternalBackupPath);
        Assert.Single(Directory.GetFiles(directory));
    }

    [Fact]
    public void SaveRefusesAnUnobservedExternalChangeEvenWithMatchingLengthAndTimestamp()
    {
        var path = Path.Combine(directory, "conflict.md");
        File.WriteAllText(path, "original");
        var lastWriteTime = File.GetLastWriteTimeUtc(path);
        var original = DocumentFile.Read(path);
        File.WriteAllText(path, "external");
        File.SetLastWriteTimeUtc(path, lastWriteTime);

        Assert.Throws<DocumentChangedException>(() =>
            DocumentFile.Save(path, "mine", original.Format, original.Version));
        Assert.Equal("external", File.ReadAllText(path));
        Assert.Single(Directory.GetFiles(directory));
    }

    [Fact]
    public void SaveNeverRecreatesADeletedFileButCanSaveANewCopy()
    {
        var path = Path.Combine(directory, "deleted.md");
        File.WriteAllText(path, "original");
        var original = DocumentFile.Read(path);
        File.Delete(path);

        Assert.Null(DocumentFile.ReadVersion(path));
        Assert.Throws<DocumentChangedException>(() =>
            DocumentFile.Save(path, "mine", original.Format, original.Version));
        Assert.False(File.Exists(path));

        var copy = Path.Combine(directory, "copy.md");
        DocumentFile.Save(copy, "mine", original.Format, null);
        Assert.Equal("mine", File.ReadAllText(copy));
    }

    [Fact]
    public void SaveAsDoesNotReplaceAFileCreatedAfterChoosingTheName()
    {
        var source = Path.Combine(directory, "source.md");
        File.WriteAllText(source, "original");
        var original = DocumentFile.Read(source);
        var destination = Path.Combine(directory, "destination.md");
        File.WriteAllText(destination, "another program");

        Assert.Throws<DocumentChangedException>(() =>
            DocumentFile.Save(destination, "mine", original.Format, null));
        Assert.Equal("another program", File.ReadAllText(destination));
        Assert.Equal("original", File.ReadAllText(source));
    }

    [Theory]
    [InlineData(new byte[] { 0xC3, 0x28 })]
    [InlineData(new byte[] { 0x61, 0x00, 0x62 })]
    [InlineData(new byte[] { 0xFF, 0xFE, 0x41 })]
    public void ReadRejectsInvalidOrBinaryText(byte[] bytes)
    {
        var path = Path.Combine(directory, "invalid.txt");
        File.WriteAllBytes(path, bytes);

        Assert.Throws<InvalidDataException>(() => DocumentFile.Read(path));
    }

    [Fact]
    public void ReadAndSaveEnforceTheByteLimitWithoutDamagingTheOriginal()
    {
        var tooLarge = Path.Combine(directory, "oversized.md");
        using (var stream = File.Create(tooLarge))
            stream.SetLength(DocumentFile.MaximumBytes + 1);
        Assert.Throws<InvalidDataException>(() => DocumentFile.Read(tooLarge));

        var valid = Path.Combine(directory, "valid.md");
        File.WriteAllText(valid, "original");
        var original = DocumentFile.Read(valid);
        var tooManyBytes = new string('字', DocumentFile.MaximumBytes / 3 + 1);
        Assert.Throws<InvalidDataException>(() =>
            DocumentFile.Save(valid, tooManyBytes, original.Format, original.Version));
        Assert.Equal("original", File.ReadAllText(valid));
    }

    [Fact]
    public void RichPreviewLimitsBothCharacterCountAndNumberOfLines()
    {
        Assert.True(DocumentFile.CanPreview("# 小文档\n\n示例内容。"));
        Assert.True(DocumentFile.CanPreview(new string('x', DocumentFile.MaximumPreviewCharacters)));
        Assert.False(DocumentFile.CanPreview(new string('x', DocumentFile.MaximumPreviewCharacters + 1)));
        Assert.False(DocumentFile.CanPreview(new string('\n', DocumentFile.MaximumPreviewLines + 1)));
    }

    public void Dispose() => Directory.Delete(directory, recursive: true);
}
