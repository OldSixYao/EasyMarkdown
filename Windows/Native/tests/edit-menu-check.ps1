function Test-EditMenu([string] $Path, [Text.UTF8Encoding] $Codec) {
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class EasyMarkdownEditMenuChecks {
    [DllImport("user32.dll")]
    private static extern uint GetMenuState(IntPtr menu, uint command, uint flags);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern IntPtr SendMessageTimeoutW(IntPtr window, uint message, IntPtr first, IntPtr second,
        uint flags, uint timeout, out IntPtr result);

    public static bool Enabled(IntPtr window, IntPtr menu, uint command) {
        IntPtr result;
        if (SendMessageTimeoutW(window, 0x0117, menu, new IntPtr(1), 0x0022, 2000, out result) == IntPtr.Zero)
            throw new Win32Exception(Marshal.GetLastWin32Error());
        var state = GetMenuState(menu, command, 0); // MF_BYCOMMAND
        if (state == UInt32.MaxValue)
            throw new InvalidOperationException("Edit menu command is missing: " + command);
        return (state & 0x0003) == 0; // MF_GRAYED | MF_DISABLED
    }
}
'@
    $undo = 1031; $redo = 1032; $cut = 1033; $copy = 1034; $paste = 1035; $selectAll = 1036
    $getSelection = 0x00B0; $getFieldLength = 0x000E
    $sciGetSelectionStart = 2143; $sciGetSelectionEnd = 2145
    $source = "# Menu actions`r`n`r`nRead and edit."
    [IO.File]::WriteAllText($Path, $source, $Codec)
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForWindow $app $mainClass ''
        $reader = Wait-For $app 'the native reading surface' { Get-VisibleControl $window $readerControl }
        $menu = [EasyMarkdownNativeChecks]::GetSubMenu([EasyMarkdownNativeChecks]::GetMenu($window), 1)
        $enabled = { param($command) [EasyMarkdownEditMenuChecks]::Enabled($window, $menu, $command) }
        $invoke = { param($command) [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $command, 0) }
        Assert-That ($reader -ne [IntPtr]::Zero -and $menu -ne [IntPtr]::Zero) 'The Edit menu or reader is missing.'
        foreach ($command in @($undo, $redo, $cut, $copy, $paste)) {
            Assert-That (-not (& $enabled $command)) "Read-only reader incorrectly enables command $command."
        }
        Assert-That (& $enabled $selectAll) 'Select All is disabled in the reader.'
        & $invoke $selectAll
        Assert-That (& $enabled $copy) 'Selecting the rendered document did not enable Copy.'

        & $invoke $showSource
        $editor = Wait-ForDocument $app $window $Path
        & $invoke $selectAll
        Assert-That (& $enabled $copy) 'Select All did not select the read-only source.'
        Assert-That (-not (& $enabled $cut) -and -not (& $enabled $paste)) 'Read-only source enables a write command.'
        Assert-That (-not (& $enabled $undo) -and -not (& $enabled $redo)) 'Read-only source enables an undo command.'

        & $invoke $toggleEditor
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciGoToPosition, $Codec.GetByteCount($source), 0)
        Assert-That (-not (& $enabled $copy) -and -not (& $enabled $cut)) 'An empty source selection enables Copy or Cut.'
        & $invoke $selectAll
        Assert-That ((& $enabled $copy) -and (& $enabled $cut)) 'Selected editable text did not enable Copy and Cut.'
        Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetSelectionStart, 0, 0) -eq 0 -and
            [EasyMarkdownNativeChecks]::Send($editor, $sciGetSelectionEnd, 0, 0) -eq $Codec.GetByteCount($source)) 'Select All did not cover the complete source.'
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciGoToPosition, $Codec.GetByteCount($source), 0)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $wmChar, 33, 1)
        Assert-That ((& $enabled $undo) -and -not (& $enabled $redo)) 'A source change did not enable only Undo.'
        & $invoke $undo
        Assert-EditorText $editor $source
        Assert-That (-not (& $enabled $undo) -and (& $enabled $redo)) 'Undo did not enable Redo in the source.'
        & $invoke $redo
        Assert-EditorText $editor ($source + '!')
        & $invoke $undo

        Assert-That (& $enabled $showSearch) 'The Edit menu disabled Find for an open document.'
        & $invoke $showSearch
        $search = Wait-For $app 'the focused search field' { Get-VisibleControl $window $searchField }
        Assert-That (-not (& $enabled $selectAll) -and -not (& $enabled $undo)) 'An empty search field inherited an editor command.'
        [void] [EasyMarkdownNativeChecks]::Send($search, $wmChar, 120, 1)
        Assert-That ((& $enabled $undo) -and -not (& $enabled $redo)) 'A query edit did not enable only Undo.'
        & $invoke $undo
        Assert-That ([EasyMarkdownNativeChecks]::Send($search, $getFieldLength, 0, 0) -eq 0) 'Undo did not target the search field.'
        Assert-That (-not (& $enabled $undo) -and (& $enabled $redo)) 'Undo did not enable Redo in the search field.'
        & $invoke $redo
        & $invoke $selectAll
        Assert-That ([EasyMarkdownNativeChecks]::Send($search, $getSelection, 0, 0) -eq 0x00010000) 'Select All did not target the search field.'
        Assert-That ((& $enabled $copy) -and (& $enabled $cut)) 'Selected search text did not enable Copy and Cut.'
        Assert-EditorText $editor $source

        & $invoke 1025
        $replacement = Wait-For $app 'the focused replacement field' { Get-VisibleControl $window 223 }
        [void] [EasyMarkdownNativeChecks]::Send($replacement, $wmChar, 121, 1)
        & $invoke $selectAll
        Assert-That ([EasyMarkdownNativeChecks]::Send($replacement, $getSelection, 0, 0) -eq 0x00010000) 'Select All did not target the replacement field.'
        & $invoke $undo
        Assert-That ([EasyMarkdownNativeChecks]::Send($replacement, $getFieldLength, 0, 0) -eq 0) 'Undo did not target the replacement field.'
        Assert-That ([EasyMarkdownNativeChecks]::Send($search, $getFieldLength, 0, 0) -eq 1) 'Undo in the replacement field changed the query.'
        Assert-EditorText $editor $source

        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
        Write-Output 'Passed Edit menu state and actions in rendered, read-only, editable, find, and replace controls.'
    }
    finally { Dispose-TestApp $app }
}

