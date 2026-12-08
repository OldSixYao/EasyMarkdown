function Test-UnavailableDocumentFont([string] $Path, [string] $SettingsCaption) {
    $family = 'EasyMarkdown Test Missing Font'
    [IO.File]::WriteAllLines($testPreferences, @('version=1', 'language=zh-Hans', "reader-font-family=$family", 'editor-font-family=Verdana'))
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForWindow $app $mainClass ''
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, 1019, [IntPtr]::Zero)
        $dialog = Wait-ForWindow $app $dialogClass $SettingsCaption
        $combo = Get-VisibleControl $dialog 4413
        $unavailable = $family + (-join [char[]](0xFF08, 0x4E0D, 0x53EF, 0x7528, 0xFF09))
        $row = [EasyMarkdownFontSettingsChecks]::FindChoice($combo, $unavailable)
        Assert-That ($row -gt 0 -and [EasyMarkdownNativeChecks]::Send($combo, 0x0147, 0, 0) -eq $row) 'The unavailable legacy reading font must appear as the shared choice.'
        [void] [EasyMarkdownNativeChecks]::Send((Get-VisibleControl $dialog 4406), 0x00F1, 0, 0) # BM_SETCHECK
        Click-Control $app $dialog $acceptDialog 'change line numbers without changing the font'
        [void] (Wait-For $app 'the line numbers preference to be saved' {
            [IO.File]::ReadAllLines($testPreferences) -contains 'show-line-numbers=0'
        })
        $preferences = [IO.File]::ReadAllLines($testPreferences)
        Assert-That ($preferences -contains "font-family=$family" -and -not ($preferences -match '^(reader|editor)-font-family=')) 'Saving another setting did not migrate and preserve the unavailable font.'

        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, 1019, [IntPtr]::Zero)
        $dialog = Wait-ForWindow $app $dialogClass $SettingsCaption
        [void] [EasyMarkdownNativeChecks]::Send((Get-VisibleControl $dialog 4413), 0x014E, 0, 0) # CB_SETCURSEL
        Click-Control $app $dialog $acceptDialog 'apply the default document font'
        [void] (Wait-For $app 'the explicit reset of the shared font' {
            [IO.File]::ReadAllLines($testPreferences) -contains 'font-family='
        })
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
    }
    finally { Dispose-TestApp $app }
    Write-Output 'Passed migration, preservation of an unavailable font, and explicit reset to default.'
}

function Test-DocumentFontSettings([string] $Path, [Text.UTF8Encoding] $Codec) {
    Add-Type -TypeDefinition @'
using System;
using System.Runtime.InteropServices;

public static class EasyMarkdownFontSettingsChecks {
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr SendMessage(IntPtr window, uint message, IntPtr wParam, string text);

    [DllImport("user32.dll")]
    private static extern bool GetScrollRange(IntPtr window, int bar, out int minimum, out int maximum);

    public static int FindChoice(IntPtr combo, string name) {
        return SendMessage(combo, 0x0158, new IntPtr(-1), name).ToInt32(); // CB_FINDSTRINGEXACT
    }

    public static int ReaderHeight(IntPtr reader) {
        int minimum, maximum;
        return GetScrollRange(reader, 1, out minimum, out maximum) ? maximum - minimum : 0;
    }
}
'@
    $originalPreferences = [IO.File]::ReadAllBytes($testPreferences)
    $source = "# iiiiiiiiiiiiiiii`r`n`r`n" + ('iiiiiiiiii ' * 65).TrimEnd() + "`r`n`r`nCode: ``sample``."
    $settingsCaption = -join [char[]](0x8BBE, 0x7F6E)
    $settingsCommand = 1019
    $selectedChoice = 0x0147 # CB_GETCURSEL
    $choiceCommand = 0x014E # CB_SETCURSEL
    $pointXFromPosition = 2164 # SCI_POINTXFROMPOSITION
    $fontName = 'Courier New'
    [IO.File]::WriteAllText($Path, $source, $Codec)
    [IO.File]::WriteAllText($testPreferences, "version=1`nlanguage=zh-Hans`nappearance=light`n", [Text.UTF8Encoding]::new($false))
    try {
        $app = Start-TestApp $Path
        try {
            $window = Wait-ForWindow $app $mainClass ''
            [void] (Wait-For $app 'the baseline reader' { Get-VisibleControl $window $readerControl })
            [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $split, 0)
            $editor = Wait-For $app 'the editable source pane' { Get-VisibleControl $window $sourceControl }
            $reader = Wait-For $app 'the split reading pane' { Get-VisibleControl $window $readerControl }
            [void] [EasyMarkdownNativeChecks]::Send($editor, $sciSetSelection, 2, 10)
            $previousWidth = [EasyMarkdownNativeChecks]::Send($editor, $pointXFromPosition, 0, 10) -
                [EasyMarkdownNativeChecks]::Send($editor, $pointXFromPosition, 0, 2)
            $previousHeight = Wait-For $app 'the initial reading layout' { [EasyMarkdownFontSettingsChecks]::ReaderHeight($reader) }

            [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $settingsCommand, [IntPtr]::Zero)
            $dialog = Wait-ForWindow $app $dialogClass $settingsCaption
            $combo = Get-VisibleControl $dialog 4413
            Assert-That ($combo -and [EasyMarkdownNativeChecks]::GetDlgItem($dialog, 4414) -eq [IntPtr]::Zero) 'Settings must expose a single shared document font selector.'
            Assert-That ((Get-VisibleControl $dialog 4404) -and (Get-VisibleControl $dialog 4405)) 'Both independent font sizes must remain adjustable.'
            Assert-That ([EasyMarkdownNativeChecks]::Send($combo, $selectedChoice, 0, 0) -eq 0) 'A preference file without a font must select the default.'
            $row = [EasyMarkdownFontSettingsChecks]::FindChoice($combo, $fontName)
            Assert-That ($row -gt 0) 'The installed font did not appear in the choices.'
            [void] [EasyMarkdownNativeChecks]::Send($combo, $choiceCommand, $row, 0)
            Click-Control $app $dialog $acceptDialog 'apply the document font'
            [void] (Wait-For $app 'both split panes to use the new font metrics' {
                $editorWidth = [EasyMarkdownNativeChecks]::Send($editor, $pointXFromPosition, 0, 10) -
                    [EasyMarkdownNativeChecks]::Send($editor, $pointXFromPosition, 0, 2)
                $editorWidth -gt $previousWidth -and [EasyMarkdownFontSettingsChecks]::ReaderHeight($reader) -gt $previousHeight
            })
            Assert-That ((Get-VisibleControl $window $sourceControl) -eq $editor -and (Get-VisibleControl $window $readerControl) -eq $reader) 'Changing the font recreated the open split panes.'
            Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetAnchor, 0, 0) -eq 2 -and
                [EasyMarkdownNativeChecks]::Send($editor, $sciGetCurrentPosition, 0, 0) -eq 10) 'Changing fonts lost the source selection.'
            Assert-EditorText $editor $source
            $preferences = [IO.File]::ReadAllLines($testPreferences)
            Assert-That ($preferences -contains "font-family=$fontName" -and
                -not ($preferences -match '^(reader|editor)-font-family=')) 'The selected font must be saved as one shared preference.'
            [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
            Assert-CleanExit $app
        }
        finally { Dispose-TestApp $app }

        $app = Start-TestApp $Path
        try {
            $window = Wait-ForWindow $app $mainClass ''
            [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $settingsCommand, [IntPtr]::Zero)
            $dialog = Wait-ForWindow $app $dialogClass $settingsCaption
            $combo = Get-VisibleControl $dialog 4413
            $row = [EasyMarkdownFontSettingsChecks]::FindChoice($combo, $fontName)
            Assert-That ($row -gt 0 -and [EasyMarkdownNativeChecks]::Send($combo, $selectedChoice, 0, 0) -eq $row) 'Restarting the app did not restore the shared font.'
            [void] [EasyMarkdownNativeChecks]::Send($combo, $choiceCommand, 0, 0)
            Click-Control $app $dialog $cancelDialog 'cancel the reset to the default font'
            [void] (Wait-For $app 'the canceled settings dialog to close' { -not [EasyMarkdownNativeChecks]::IsWindow($dialog) })
            $preferences = [IO.File]::ReadAllLines($testPreferences)
            Assert-That ($preferences -contains "font-family=$fontName") 'Cancel overwrote the saved font choice.'
            [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
            Assert-CleanExit $app
        }
        finally { Dispose-TestApp $app }
        Write-Output 'Passed a shared font choice, live updates in both panes, reload and cancellation.'
        Test-UnavailableDocumentFont $Path $settingsCaption
    }
    finally { [IO.File]::WriteAllBytes($testPreferences, $originalPreferences) }
}
