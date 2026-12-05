using Markdig.Extensions.Tables;
using Markdig.Extensions.TaskLists;
using Markdig.Syntax;
using Markdig.Syntax.Inlines;
using System.Text;
using Xunit;

namespace EasyMarkdown.Core.Tests;

public sealed class LightweightMarkdownTests
{
    [Fact]
    public void DefaultReadingParsesHeadingsTablesTasksAndCode()
    {
        const string source = """
            # **中文** 标题

            | 列一 | 列二 |
            | --- | --- |
            | 甲 | 乙 |

            - [x] 完成

            ```text
            一行代码
            ```
            """;

        var document = Assert.IsType<MarkdownDocument>(LightweightMarkdown.TryParse(source));
        var heading = Assert.Single(document.Descendants<HeadingBlock>());
        Assert.Equal(1, heading.Level);
        Assert.Single(heading.Inline!.Descendants<EmphasisInline>());
        Assert.Single(document.Descendants().OfType<Table>());
        Assert.True(Assert.Single(document.Descendants().OfType<TaskList>()).Checked);
        Assert.Single(document.Descendants<FencedCodeBlock>());
    }

    [Fact]
    public void HundredKibibyteDocumentStillOpensInLightweightReading()
    {
        var paragraph = new string('字', 185);
        var source = string.Concat(Enumerable.Range(1, 180).Select(index => $"## 第 {index} 节\n\n**内容** {paragraph}\n\n"));

        Assert.InRange(Encoding.UTF8.GetByteCount(source), 100 * 1024, 105 * 1024);
        var document = Assert.IsType<MarkdownDocument>(LightweightMarkdown.TryParse(source));
        Assert.Equal(180, document.Descendants<HeadingBlock>().Count());
    }

    [Fact]
    public void RawHtmlIsRepresentedAsText()
    {
        const string source = "<section>原文</section>\n\n行内 <em>原文</em>。";

        var document = Assert.IsType<MarkdownDocument>(LightweightMarkdown.TryParse(source));
        Assert.Empty(document.Descendants<HtmlBlock>());
        Assert.Empty(document.Descendants().OfType<HtmlInline>());
        Assert.Contains("<section>原文</section>", document.Descendants().OfType<LiteralInline>().Select(inline => inline.Content.ToString()));
    }

    [Fact]
    public void ManyFormattedNodesFallBackToTheSourceViewer()
    {
        var source = string.Concat(Enumerable.Repeat("**字** **词**\n\n", LightweightMarkdown.MaximumNodes / 4));

        Assert.True(DocumentFile.CanPreview(source));
        Assert.Null(LightweightMarkdown.TryParse(source));
    }

    [Fact]
    public void ParserDepthLimitFallsBackToTheSourceViewer()
    {
        var source = string.Concat(Enumerable.Repeat("**字** ", LightweightMarkdown.MaximumNodes));

        Assert.Null(LightweightMarkdown.TryParse(source));
    }

    [Fact]
    public void LargeSourceFallsBackToTheSourceViewer()
    {
        Assert.NotNull(LightweightMarkdown.TryParse(new string('a', LightweightMarkdown.MaximumCharacters)));
        Assert.Null(LightweightMarkdown.TryParse(new string('a', LightweightMarkdown.MaximumCharacters + 1)));
    }
}
