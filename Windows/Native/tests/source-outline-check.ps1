function Select-SourceOutlineHeading([IntPtr] $Window, [IntPtr] $Outline, [int] $Row) {
    [void] [EasyMarkdownNativeChecks]::Send($Outline, $listSetSelection, $Row, 0)
    [EasyMarkdownNativeChecks]::Post($Window, $wmCommand, $outlineControl -bor $listSelectionChanged, $Outline)
}

function Test-SourceOutline([string] $Path, [string] $Unicode, [Text.UTF8Encoding] $Codec) {
    $outlineButton = 229
    $buttonGetCheck = 0x00F0
    $getOutlineSelection = 0x0188
    $padding = "Body for scrolling.`r`n`r`n" * 80
    $fence = '```'
    $last = "## Last $Unicode"
    $source = "# Start $Unicode`r`n`r`n$fence`r`n# Inside code`r`n$fence`r`n`r`nSetext heading`r`n----`r`n`r`n" +
        $padding + "$last`r`n`r`nEnd."
    $offset = $Codec.GetByteCount($source.Substring(0, $source.IndexOf($last, [StringComparison]::Ordinal)))
    [IO.File]::WriteAllText($Path, $source, $Codec)
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForWindow $app $mainClass ''
        [void] (Wait-ForReader $app $window)
        $button = Wait-For $app 'the document Outline button' { Get-VisibleControl $window $outlineButton }
        Click-Control $app $window $outlineButton 'hide the outline before switching views'
        [void] (Wait-For $app 'the hidden outline' { -not (Get-VisibleControl $window $outlineControl) })

        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $showSource, 0)
        $editor = Wait-ForDocument $app $window $Path
        Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetReadOnly, 0, 0) -ne 0) 'The original source should be read-only.'
        Assert-That ([EasyMarkdownNativeChecks]::IsWindowEnabled($button)) 'The Outline button is disabled in the source view.'
        Assert-That (-not (Get-VisibleControl $window $outlineControl)) 'Switching views reset the hidden outline preference.'
        Click-Control $app $window $outlineButton 'show the outline in read-only source'
        $outline = Wait-For $app 'the read-only source outline' { Get-VisibleControl $window $outlineControl }
        Assert-That ([EasyMarkdownNativeChecks]::Send($outline, $listGetCount, 0, 0) -eq 3) 'The source outline did not distinguish Markdown headings from fenced code.'
        $before = [EasyMarkdownNativeChecks]::Send($editor, $sciGetFirstVisibleLine, 0, 0)
        Select-SourceOutlineHeading $window $outline 2
        [void] (Wait-For $app 'the offscreen source heading' {
            [EasyMarkdownNativeChecks]::Send($editor, $sciGetCurrentPosition, 0, 0) -eq $offset -and
                [EasyMarkdownNativeChecks]::Send($editor, $sciGetFirstVisibleLine, 0, 0) -gt $before
        })
        Assert-That (-not (Get-VisibleControl $window $readerControl) -and
            [EasyMarkdownNativeChecks]::Send($editor, $sciGetReadOnly, 0, 0) -ne 0) 'Clicking a heading changed the source mode.'

        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $toggleEditor, 0)
        Assert-That ([EasyMarkdownNativeChecks]::IsWindowEnabled($button) -and
            [EasyMarkdownNativeChecks]::Send($button, $buttonGetCheck, 0, 0) -eq 1) 'The outline is unavailable in editable source.'
        Click-Control $app $window $outlineButton 'hide the outline in editable source'
        [void] (Wait-For $app 'the hidden editable outline' { -not (Get-VisibleControl $window $outlineControl) })
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $showOutline, 0)
        $outline = Wait-For $app 'the outline reopened from the Document command' { Get-VisibleControl $window $outlineControl }

        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciGoToPosition, 0, 0)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciNewLine, 0, 0)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciNewLine, 0, 0)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciGoToPosition, 0, 0)
        foreach ($character in '# Added'.ToCharArray()) {
            [void] [EasyMarkdownNativeChecks]::Send($editor, $wmChar, [int]$character, 1)
        }
        [void] (Wait-For $app 'the updated outline after editing' {
            [EasyMarkdownNativeChecks]::Send($outline, $listGetCount, 0, 0) -eq 4
        })
        $inserted = "# Added`r`n`r`n"
        $updatedOffset = $offset + $Codec.GetByteCount($inserted)
        Select-SourceOutlineHeading $window $outline 3
        [void] (Wait-For $app 'the heading at its updated source offset' {
            [EasyMarkdownNativeChecks]::Send($editor, $sciGetCurrentPosition, 0, 0) -eq $updatedOffset
        })
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciGoToPosition, 0, 0)
        [void] (Wait-For $app 'outline selection following the source caret' {
            [EasyMarkdownNativeChecks]::Send($outline, $getOutlineSelection, 0, 0) -eq 0
        })
        Assert-That ((Get-VisibleControl $window $sourceControl) -eq $editor -and
            -not (Get-VisibleControl $window $readerControl) -and
            [EasyMarkdownNativeChecks]::Send($editor, $sciGetReadOnly, 0, 0) -eq 0) 'Outline navigation replaced the editable view.'
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $save, 0)
        Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($inserted + $source))
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciSelectAll, 0, 0)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $wmChar, [int][char]'a', 0)
        [void] (Wait-For $app 'the outline hidden after removing all headings' {
            -not (Get-VisibleControl $window $outlineControl) -and -not [EasyMarkdownNativeChecks]::IsWindowEnabled($button)
        })
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciUndo, 0, 0)
        [void] (Wait-For $app 'the outline back after undo' {
            (Get-VisibleControl $window $outlineControl) -and [EasyMarkdownNativeChecks]::IsWindowEnabled($button) -and
                [EasyMarkdownNativeChecks]::Send($outline, $listGetCount, 0, 0) -eq 4
        })
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
        Write-Output 'Passed Outline toggling, heading navigation and live updates in both source modes.'
    }
    finally { Dispose-TestApp $app }
}
