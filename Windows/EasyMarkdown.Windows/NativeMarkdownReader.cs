using System.Diagnostics;
using System.Text;
using System.Windows;
using System.Windows.Automation;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Media;
using System.Windows.Navigation;
using Markdig.Extensions.TaskLists;
using Markdig.Renderers.Html;
using Markdig.Syntax;
using Markdig.Syntax.Inlines;
using MarkdownTable = Markdig.Extensions.Tables.Table;
using MarkdownTableCell = Markdig.Extensions.Tables.TableCell;
using MarkdownTableRow = Markdig.Extensions.Tables.TableRow;
using DocumentBlock = System.Windows.Documents.Block;
using DocumentList = System.Windows.Documents.List;
using DocumentInline = System.Windows.Documents.Inline;

namespace EasyMarkdown.Windows;

internal sealed record OutlineHeading(string Title, int Level, string? Anchor, Paragraph? Target = null)
{
    public Thickness Indent => new(5 + (Math.Clamp(Level, 1, 6) - 1) * 10, 3, 4, 3);
}

internal sealed class NativeMarkdownReader : RichTextBox
{
    private static readonly FontFamily CodeFont = new("Consolas");
    private readonly List<Paragraph> paragraphs = [];
    private readonly List<OutlineHeading> headings = [];
    private readonly List<(Paragraph Paragraph, int Count)> searchGroups = [];
    private string searchQuery = "";
    private int searchCount;
    private int searchIndex = -1;
    private OutlineHeading? activeHeading;

    public IReadOnlyList<OutlineHeading> Headings => headings;
    public event Action<OutlineHeading?>? ActiveHeadingChanged;
    public event Action<string>? Status;

    public NativeMarkdownReader(MarkdownDocument markdown)
    {
        AutomationProperties.SetName(this, "轻量排版正文");
        AutomationProperties.SetAutomationId(this, "NativeReader");
        IsReadOnly = true;
        IsUndoEnabled = false;
        IsDocumentEnabled = true;
        IsInactiveSelectionHighlightEnabled = true;
        BorderThickness = new Thickness(0);
        MaxWidth = 900;
        VerticalScrollBarVisibility = ScrollBarVisibility.Auto;
        Document = new FlowDocument { FontSize = 16, PagePadding = new Thickness(30, 22, 30, 48), LineHeight = 24 };
        AppendBlocks(Document.Blocks, markdown);
        AddHandler(Hyperlink.RequestNavigateEvent, new RequestNavigateEventHandler(OnLink));
        AddHandler(ScrollViewer.ScrollChangedEvent, new ScrollChangedEventHandler(OnScroll));
    }

    private void AppendBlocks(BlockCollection output, ContainerBlock blocks)
    {
        foreach (var block in blocks)
        {
            var rendered = RenderBlock(block);
            if (rendered is not null)
                output.Add(rendered);
        }
    }

    private DocumentBlock? RenderBlock(Markdig.Syntax.Block block)
    {
        switch (block)
        {
            case HeadingBlock heading:
                var title = MakeParagraph(heading.Inline);
                title.FontWeight = FontWeights.SemiBold;
                title.FontSize = heading.Level switch { 1 => 29, 2 => 23, 3 => 19, _ => 17 };
                title.Margin = new Thickness(0, 12, 0, 7);
                headings.Add(new OutlineHeading(PlainText(title).Trim(), heading.Level, heading.TryGetAttributes()?.Id, title));
                return title;
            case ParagraphBlock paragraph:
                return MakeParagraph(paragraph.Inline);
            case CodeBlock code:
                var codeParagraph = MakeParagraph(null);
                codeParagraph.Inlines.Add(new Run(code.Lines.ToString()));
                codeParagraph.FontFamily = CodeFont;
                codeParagraph.FontSize = 14;
                codeParagraph.Padding = new Thickness(10, 6, 10, 6);
                codeParagraph.SetResourceReference(TextElement.BackgroundProperty, SystemColors.ControlBrushKey);
                return codeParagraph;
            case QuoteBlock quote:
                var section = new Section { BorderThickness = new Thickness(2, 0, 0, 0), Padding = new Thickness(12, 0, 0, 0) };
                section.SetResourceReference(DocumentBlock.BorderBrushProperty, SystemColors.ControlDarkBrushKey);
                AppendBlocks(section.Blocks, quote);
                return section;
            case ListBlock list:
                return RenderList(list);
            case MarkdownTable table:
                return RenderTable(table);
            case ThematicBreakBlock:
                var separator = new Paragraph { BorderThickness = new Thickness(0, 0, 0, 1), Margin = new Thickness(0, 4, 0, 9) };
                separator.SetResourceReference(DocumentBlock.BorderBrushProperty, SystemColors.ControlLightBrushKey);
                return separator;
            default:
                return null;
        }
    }

    private Paragraph MakeParagraph(ContainerInline? content)
    {
        var paragraph = new Paragraph { Margin = new Thickness(0, 0, 0, 8) };
        AppendInlines(paragraph.Inlines, content);
        paragraphs.Add(paragraph);
        return paragraph;
    }

    private DocumentList RenderList(ListBlock source)
    {
        var result = new DocumentList { MarkerStyle = source.IsOrdered ? TextMarkerStyle.Decimal : TextMarkerStyle.Disc };
        if (source.IsOrdered && int.TryParse(source.OrderedStart, out var start))
            result.StartIndex = Math.Max(1, start);
        foreach (var child in source.OfType<ListItemBlock>())
        {
            var item = new ListItem();
            AppendBlocks(item.Blocks, child);
            result.ListItems.Add(item);
        }
        return result;
    }

    private Table RenderTable(MarkdownTable source)
    {
        var table = new Table { CellSpacing = 0, Margin = new Thickness(0, 4, 0, 10) };
        var rows = new TableRowGroup();
        table.RowGroups.Add(rows);
        foreach (var sourceRow in source.OfType<MarkdownTableRow>())
        {
            var row = new TableRow();
            foreach (var sourceCell in sourceRow.OfType<MarkdownTableCell>())
            {
                var cell = new TableCell { Padding = new Thickness(8, 4, 8, 0), BorderThickness = new Thickness(0, 0, 1, 1) };
                cell.SetResourceReference(TableCell.BorderBrushProperty, SystemColors.ControlDarkBrushKey);
                if (sourceRow.IsHeader)
                {
                    cell.FontWeight = FontWeights.SemiBold;
                    cell.SetResourceReference(TextElement.BackgroundProperty, SystemColors.ControlBrushKey);
                }
                AppendBlocks(cell.Blocks, sourceCell);
                row.Cells.Add(cell);
            }
            rows.Rows.Add(row);
        }
        return table;
    }

    private static void AppendInlines(InlineCollection output, ContainerInline? container, bool allowLinks = true)
    {
        for (var inline = container?.FirstChild; inline is not null; inline = inline.NextSibling)
        {
            var rendered = RenderInline(inline, allowLinks);
            if (rendered is not null)
                output.Add(rendered);
        }
    }

    private static DocumentInline? RenderInline(Markdig.Syntax.Inlines.Inline inline, bool allowLinks)
    {
        switch (inline)
        {
            case LiteralInline literal:
                return new Run(literal.Content.ToString());
            case HtmlEntityInline entity:
                return new Run(entity.Transcoded.ToString());
            case CodeInline code:
                var inlineCode = new Run(code.Content) { FontFamily = CodeFont };
                inlineCode.SetResourceReference(TextElement.BackgroundProperty, SystemColors.ControlBrushKey);
                return inlineCode;
            case LineBreakInline lineBreak:
                return lineBreak.IsHard ? new LineBreak() : new Run(" ");
            case TaskList task:
                return new Run(task.Checked ? "☑ " : "☐ ");
            case EmphasisInline emphasis:
                var styled = new Span();
                if (emphasis.DelimiterChar == '~')
                    styled.TextDecorations = TextDecorations.Strikethrough;
                else if (emphasis.DelimiterCount == 2)
                    styled.FontWeight = FontWeights.Bold;
                else
                    styled.FontStyle = FontStyles.Italic;
                AppendInlines(styled.Inlines, emphasis, allowLinks);
                return styled;
            case LinkInline { IsImage: true } image:
                var caption = new Span { FontStyle = FontStyles.Italic };
                caption.SetResourceReference(TextElement.ForegroundProperty, SystemColors.GrayTextBrushKey);
                caption.Inlines.Add(new Run(image.FirstChild is null ? "[图片]" : "[图片："));
                if (image.FirstChild is not null)
                {
                    AppendInlines(caption.Inlines, image, allowLinks: false);
                    caption.Inlines.Add(new Run("]"));
                }
                return caption;
            case LinkInline link:
                var label = allowLinks ? MakeLink(link.GetDynamicUrl?.Invoke() ?? link.Url) : new Span();
                AppendInlines(label.Inlines, link, allowLinks: false);
                return label;
            case AutolinkInline autoLink:
                var autoLabel = allowLinks ? MakeLink(autoLink.Url) : new Span();
                autoLabel.Inlines.Add(new Run(autoLink.Url));
                return autoLabel;
            case ContainerInline nested:
                var span = new Span();
                AppendInlines(span.Inlines, nested, allowLinks);
                return span;
            default:
                return null;
        }
    }

    private static Span MakeLink(string? target)
    {
        if (target?.StartsWith('#') == true && Uri.TryCreate(target, UriKind.Relative, out var anchor))
            return new Hyperlink { NavigateUri = anchor };
        if (Uri.TryCreate(target, UriKind.Absolute, out var url) && url.Scheme is "http" or "https")
            return new Hyperlink { NavigateUri = url };
        return new Span();
    }

    private void OnLink(object sender, RequestNavigateEventArgs e)
    {
        e.Handled = true;
        if (!e.Uri.IsAbsoluteUri)
        {
            var anchor = Uri.UnescapeDataString(e.Uri.OriginalString[1..]);
            if (headings.Find(heading => heading.Anchor == anchor) is { } target)
                JumpTo(target);
            return;
        }
        if (e.Uri.Scheme is not ("http" or "https"))
            return;
        try { Process.Start(new ProcessStartInfo(e.Uri.AbsoluteUri) { UseShellExecute = true })?.Dispose(); }
        catch (System.ComponentModel.Win32Exception) { Status?.Invoke("系统无法打开该链接。"); }
    }

    public void JumpTo(OutlineHeading heading)
    {
        if (heading.Target is { } paragraph)
            Reveal(paragraph, paragraph.ContentStart);
    }

    private void OnScroll(object sender, ScrollChangedEventArgs e)
    {
        if (headings.Count == 0 || e.VerticalChange == 0 || GetPositionFromPoint(new Point(40, 20), true) is not { } top)
            return;
        var low = 0;
        var high = headings.Count;
        while (low < high)
        {
            var middle = (low + high) / 2;
            if (headings[middle].Target!.ContentStart.CompareTo(top) <= 0)
                low = middle + 1;
            else
                high = middle;
        }
        var current = headings[Math.Max(0, low - 1)];
        if (activeHeading == current)
            return;
        activeHeading = current;
        ActiveHeadingChanged?.Invoke(current);
    }

    public (int Count, int Index) Find(string query, int direction)
    {
        if (query != searchQuery)
        {
            if (searchIndex >= 0)
                Selection.Select(Selection.Start, Selection.Start);
            searchQuery = query;
            searchGroups.Clear();
            searchCount = 0;
            searchIndex = -1;
            if (query.Length == 0)
                return (0, -1);

            foreach (var paragraph in paragraphs)
            {
                var count = MatchOffsets(PlainText(paragraph), query).Count();
                if (count == 0)
                    continue;
                searchCount += count;
                searchGroups.Add((paragraph, count));
            }
            if (searchCount > 0)
                searchIndex = direction < 0 ? searchCount - 1 : 0;
        }
        else if (searchCount > 0)
        {
            searchIndex = (searchIndex + direction + searchCount) % searchCount;
        }

        var indexInGroup = searchIndex;
        foreach (var (paragraph, count) in searchGroups)
        {
            if (indexInGroup >= count)
            {
                indexInGroup -= count;
                continue;
            }
            var offset = MatchOffsets(PlainText(paragraph), query).ElementAt(indexInGroup);
            var first = PositionAt(paragraph, offset);
            var last = PositionAt(paragraph, offset + query.Length);
            Selection.Select(first, last);
            Reveal(paragraph, first);
            break;
        }
        return (searchCount, searchIndex);
    }

    private static IEnumerable<int> MatchOffsets(string text, string query)
    {
        var offset = 0;
        while ((offset = text.IndexOf(query, offset, StringComparison.OrdinalIgnoreCase)) >= 0)
        {
            yield return offset;
            offset += query.Length;
        }
    }

    private void Reveal(Paragraph paragraph, TextPointer pointer)
    {
        paragraph.BringIntoView();
        var bounds = pointer.GetCharacterRect(LogicalDirection.Forward);
        if (!bounds.IsEmpty)
            ScrollToVerticalOffset(Math.Max(0, VerticalOffset + bounds.Top - 16));
    }

    private static IEnumerable<TextPointer> TextPositions(Paragraph paragraph)
    {
        var end = paragraph.ContentEnd;
        for (var pointer = paragraph.ContentStart; pointer is not null && pointer.CompareTo(end) < 0;
             pointer = pointer.GetNextContextPosition(LogicalDirection.Forward))
            yield return pointer;
    }

    private static bool IsHardBreak(TextPointer pointer) =>
        pointer.GetPointerContext(LogicalDirection.Forward) == TextPointerContext.ElementStart &&
        pointer.GetAdjacentElement(LogicalDirection.Forward) is LineBreak;

    private static string PlainText(Paragraph paragraph)
    {
        var text = new StringBuilder();
        foreach (var pointer in TextPositions(paragraph))
        {
            if (pointer.GetPointerContext(LogicalDirection.Forward) == TextPointerContext.Text)
                text.Append(pointer.GetTextInRun(LogicalDirection.Forward));
            else if (IsHardBreak(pointer))
                text.Append('\n');
        }
        return text.ToString();
    }

    private static TextPointer PositionAt(Paragraph paragraph, int offset)
    {
        foreach (var pointer in TextPositions(paragraph))
        {
            var length = pointer.GetTextRunLength(LogicalDirection.Forward);
            if (length > 0 && offset <= length)
                return pointer.GetPositionAtOffset(offset, LogicalDirection.Forward)!;
            offset -= IsHardBreak(pointer) ? 1 : length;
        }
        return paragraph.ContentEnd;
    }
}
