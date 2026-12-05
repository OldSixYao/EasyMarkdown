using Markdig;
using Markdig.Extensions.AutoIdentifiers;
using Markdig.Extensions.EmphasisExtras;
using Markdig.Syntax;

namespace EasyMarkdown.Core;

public static class LightweightMarkdown
{
    public const int MaximumCharacters = 160_000;
    public const int MaximumNodes = 6_000;

    private static readonly Lazy<MarkdownPipeline> Pipeline = new(() =>
        new MarkdownPipelineBuilder { MaximumNestingDepth = 32 }
            .DisableHtml()
            .UseAutoIdentifiers(AutoIdentifierOptions.GitHub)
            .UsePipeTables()
            .UseTaskLists()
            .UseEmphasisExtras(EmphasisExtraOptions.Strikethrough)
            .Build());

    public static MarkdownDocument? TryParse(string source)
    {
        if (source.Length > MaximumCharacters || !DocumentFile.CanPreview(source))
            return null;

        var pipeline = Pipeline.Value;
        MarkdownDocument document;
        try
        {
            lock (pipeline)
                document = Markdown.Parse(source, pipeline);
        }
        catch (ArgumentException)
        {
            // Markdig rejects documents beyond its nesting limits.
            return null;
        }
        return document.Descendants().Take(MaximumNodes + 1).Count() <= MaximumNodes ? document : null;
    }
}
