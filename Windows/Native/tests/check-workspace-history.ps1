[CmdletBinding()]
param([Parameter(Mandatory)] [string] $Executable)

. (Join-Path $PSScriptRoot native-window-harness.ps1) -Executable $Executable

$documentTabControl = 221
$tabCount = 0x1304  # TCM_GETITEMCOUNT
$openRecentMenu = 0x0117 # WM_INITMENUPOPUP
$draftRecoveryButton = 3301
$recentOpeningCommand = 1180
$clearRecentCommand = 1193
$previousWorkspaceTab = 1022
$exitApplication = 1024
$restoreDraftTitle = -join [char[]](0x6062, 0x590D, 0x8349, 0x7A3F)

function Wait-ForSource([Diagnostics.Process] $App, [string] $Path) {
    $leaf = [IO.Path]::GetFileName($Path)
    Wait-For $App "the window showing $leaf" {
        $handle = [EasyMarkdownNativeChecks]::FindWindow($App.Id, $mainClass, '')
        if ($handle -ne [IntPtr]::Zero -and [EasyMarkdownNativeChecks]::Caption($handle).Contains($leaf) -and
            (Get-VisibleControl $handle $sourceControl)) { $handle }
    }
}

function Test-Draft([string] $Path, [Text.UTF8Encoding] $Codec) {
    $source = "Original`r`nText"
    [IO.File]::WriteAllText($Path, $source, $Codec)
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForSource $app $Path
        $editor = Get-VisibleControl $window $sourceControl
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $toggleEditor, 0)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciGoToPosition, $Codec.GetByteCount($source), 0)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $wmChar, 0x21, 1)
        Assert-EditorText $editor ($source + '!')
        [void] (Wait-For $app 'the background draft' {
            $written = @(Get-ChildItem -LiteralPath (Join-Path $env:EASYMARKDOWN_TEST_DATA Drafts) -Filter '*.draft' -ErrorAction SilentlyContinue)
            $written.Count -eq 1
        })
    }
    finally { Dispose-TestApp $app }

    $app = Start-TestApp $Path
    try {
        $dialog = Wait-ForWindow $app $dialogClass $restoreDraftTitle
        [EasyMarkdownNativeChecks]::Post($dialog, $taskDialogClickButton, $draftRecoveryButton, [IntPtr]::Zero)
        $window = Wait-ForSource $app $Path
        $editor = Get-VisibleControl $window $sourceControl
        Assert-EditorText $editor ($source + '!')
        Assert-That (Test-IsModified $window $editor) 'A restored draft is not marked modified.'
        Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($source))
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $save, 0)
        Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($source + '!'))
        $left = @(Get-ChildItem -LiteralPath (Join-Path $env:EASYMARKDOWN_TEST_DATA Drafts) -Filter '*.draft')
        Assert-That ($left.Count -eq 0) 'Saving the recovered document left a stale draft.'
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
    }
    finally { Dispose-TestApp $app }
    Write-Output 'Passed interrupted editing, background draft recovery, original file protection and cleanup after save.'
}

function Test-DocumentTabs([string] $First, [string] $Second, [Text.UTF8Encoding] $Codec) {
    [IO.File]::WriteAllText($First, 'First file', $Codec)
    [IO.File]::WriteAllText($Second, 'Second file', $Codec)
    $app = Start-TestDocuments @($First, $First, $Second)
    try {
        $window = Wait-ForSource $app $Second
        $tabs = Wait-For $app 'the tab control' { Get-VisibleControl $window $documentTabControl }
        Assert-That ([EasyMarkdownNativeChecks]::Send($tabs, $tabCount, 0, 0) -eq 2) 'Opening a path twice produced a duplicate tab.'
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $previousWorkspaceTab, [IntPtr]::Zero)
        $window = Wait-ForSource $app $First
        $editor = Get-VisibleControl $window $sourceControl
        Assert-EditorText $editor 'First file'
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $closeDocument, [IntPtr]::Zero)
        $window = Wait-ForSource $app $Second
        Assert-EditorText (Get-VisibleControl $window $sourceControl) 'Second file'
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $exitApplication, [IntPtr]::Zero)
        Assert-CleanExit $app
    }
    finally { Dispose-TestApp $app }
    Write-Output 'Passed opening multiple paths, tab reuse, tab switching and closing to the neighboring document.'
}

function Test-OpenInRunningInstance([string] $First, [string] $Second, [Text.UTF8Encoding] $Codec) {
    [IO.File]::WriteAllText($First, 'Existing', $Codec)
    [IO.File]::WriteAllText($Second, 'Forwarded', $Codec)
    $app = Start-TestApp $First
    try {
        [void] (Wait-ForSource $app $First)
        $launcher = Start-TestApp $Second
        try { Assert-CleanExit $launcher }
        finally { Dispose-TestApp $launcher }
        $window = Wait-ForSource $app $Second
        Assert-EditorText (Get-VisibleControl $window $sourceControl) 'Forwarded'
        $tabs = Wait-For $app 'the active tab set' { Get-VisibleControl $window $documentTabControl }
        Assert-That ([EasyMarkdownNativeChecks]::Send($tabs, $tabCount, 0, 0) -eq 2) 'The second process did not add a tab to the first instance.'
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $exitApplication, [IntPtr]::Zero)
        Assert-CleanExit $app
    }
    finally { Dispose-TestApp $app }
    Write-Output 'Passed forwarding a command-line document to the running process.'
}

function Test-RecentDocuments([string] $Path, [Text.UTF8Encoding] $Codec) {
    # Record this path last so its command is independent of other fixtures.
    [IO.File]::WriteAllText($Path, 'Recent file', $Codec)
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForSource $app $Path
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
    }
    finally { Dispose-TestApp $app }
    $app = Start-TestApp
    try {
        $window = Wait-ForWindow $app $mainClass 'EasyMarkdown'
        $fileMenu = [EasyMarkdownNativeChecks]::GetSubMenu([EasyMarkdownNativeChecks]::GetMenu($window), 0)
        $recent = [EasyMarkdownNativeChecks]::GetSubMenu($fileMenu, 2)
        Assert-That ($recent -ne [IntPtr]::Zero) 'The Recent Files menu is missing.'
        [EasyMarkdownNativeChecks]::PostPointer($window, $openRecentMenu, $recent, [IntPtr]::Zero)
        [void] (Wait-For $app 'the recent file command' {
            [EasyMarkdownNativeChecks]::GetMenuItemID($recent, 0) -eq $recentOpeningCommand
        })
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $recentOpeningCommand, [IntPtr]::Zero)
        $window = Wait-ForSource $app $Path
        Assert-EditorText (Get-VisibleControl $window $sourceControl) 'Recent file'
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $clearRecentCommand, 0)
        Assert-That ([EasyMarkdownNativeChecks]::GetMenuItemID($recent, 0) -eq 0) 'The cleared menu still lists a document.'
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
    }
    finally { Dispose-TestApp $app }
    Write-Output 'Passed recent document persistence, reopening, and clearing.'
}

function Test-ReadingPosition([string] $Path, [Text.UTF8Encoding] $Codec) {
    $text = "First`r`n" + ("A line of text.`r`n" * 450) + "Last`r`n"
    [IO.File]::WriteAllText($Path, $text, $Codec)
    $topLine = 166
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForSource $app $Path
        $editor = Get-VisibleControl $window $sourceControl
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciSetFirstVisibleLine, $topLine, 0)
        Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetFirstVisibleLine, 0, 0) -eq $topLine) 'The original window did not scroll.'
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
    }
    finally { Dispose-TestApp $app }
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForSource $app $Path
        $editor = Get-VisibleControl $window $sourceControl
        [void] (Wait-For $app 'the restored source line' {
            [EasyMarkdownNativeChecks]::Send($editor, $sciGetFirstVisibleLine, 0, 0) -eq $topLine
        })
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
    }
    finally { Dispose-TestApp $app }
    Write-Output 'Passed restoration of the reading position after restarting the app.'
}

function Test-ExitProtectsAllWindows([string] $Directory, [Text.UTF8Encoding] $Codec) {
    [IO.File]::WriteAllText($testPreferences, "version=1`nlanguage=zh-Hans`ndocument-tabs=0`n", [Text.UTF8Encoding]::new($false))
    $first = Join-Path $Directory 'first window.txt'
    $second = Join-Path $Directory 'second window.txt'
    [IO.File]::WriteAllText($first, 'first', $Codec)
    [IO.File]::WriteAllText($second, 'second', $Codec)
    $app = Start-TestDocuments @($first, $second)
    try {
        $suffix = ' ' + [char]0x2014 + ' EasyMarkdown'
        $firstTitle = [IO.Path]::GetFileName($first) + $suffix
        $secondTitle = [IO.Path]::GetFileName($second) + $suffix
        $one = Wait-ForWindow $app $mainClass $firstTitle
        $two = Wait-ForWindow $app $mainClass $secondTitle
        [void] [EasyMarkdownNativeChecks]::Send($one, $wmCommand, $toggleEditor, 0)
        [void] [EasyMarkdownNativeChecks]::Send($two, $wmCommand, $toggleEditor, 0)
        $firstEditor = Get-VisibleControl $one $sourceControl
        $secondEditor = Get-VisibleControl $two $sourceControl
        [void] [EasyMarkdownNativeChecks]::Send($secondEditor, $wmChar, 0x21, 1)
        [EasyMarkdownNativeChecks]::Post($two, $wmCommand, $exitApplication, [IntPtr]::Zero)
        $dialog = Wait-ForWindow $app $dialogClass $unsavedCaption
        [void] [EasyMarkdownNativeChecks]::Send($firstEditor, $wmChar, 0x21, 1)
        Assert-EditorText $firstEditor 'first'
        [EasyMarkdownNativeChecks]::Post($dialog, $taskDialogClickButton, $cancelDialog, [IntPtr]::Zero)
        [void] (Wait-For $app 'both editors becoming editable after canceling Quit' {
            [EasyMarkdownNativeChecks]::Send($firstEditor, $sciGetReadOnly, 0, 0) -eq 0 -and
                [EasyMarkdownNativeChecks]::Send($secondEditor, $sciGetReadOnly, 0, 0) -eq 0
        })
        Assert-That (Test-IsModified $two $secondEditor) 'Canceling Quit discarded an existing edit.'
        [EasyMarkdownNativeChecks]::Post($two, $wmCommand, $exitApplication, [IntPtr]::Zero)
        $dialog = Wait-ForWindow $app $dialogClass $unsavedCaption
        [EasyMarkdownNativeChecks]::Post($dialog, $taskDialogClickButton, $discardChanges, [IntPtr]::Zero)
        Assert-CleanExit $app
        Assert-FileBytes $first ($Codec.GetPreamble() + $Codec.GetBytes('first'))
        Assert-FileBytes $second ($Codec.GetPreamble() + $Codec.GetBytes('second'))
    }
    finally { Dispose-TestApp $app }
    Write-Output 'Passed concurrent-window edit protection during Quit and restored editability after cancel.'
}

$directory = Join-Path $env:EASYMARKDOWN_TEST_DATA fixtures
[void] [IO.Directory]::CreateDirectory($directory)
$codec = [Text.UTF8Encoding]::new($true, $true)
Test-Draft (Join-Path $directory draft.txt) $codec
Test-DocumentTabs (Join-Path $directory two-a.txt) (Join-Path $directory two-b.txt) $codec
Test-OpenInRunningInstance (Join-Path $directory existing.txt) (Join-Path $directory forwarded.txt) $codec
Test-RecentDocuments (Join-Path $directory recent.txt) $codec
Test-ReadingPosition (Join-Path $directory position.txt) $codec
Test-ExitProtectsAllWindows $directory $codec
