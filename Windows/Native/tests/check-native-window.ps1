[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Executable,
    [switch] $EditMenuOnly,
    [switch] $WorkspaceToolbarOnly,
    [switch] $CompositionOnly,
    [switch] $DividerDragOnly,
    [switch] $AppearanceOnly,
    [switch] $SourceOutlineOnly,
    [switch] $FontsOnly
)

. (Join-Path $PSScriptRoot native-window-harness.ps1) -Executable $Executable
. (Join-Path $PSScriptRoot edit-menu-check.ps1)
. (Join-Path $PSScriptRoot source-outline-check.ps1)
. (Join-Path $PSScriptRoot font-settings-check.ps1)

function Test-EmptyWindow([string] $Path, [string] $Source) {
    $app = Start-TestApp
    try {
        $window = Wait-ForWindow $app $mainClass ''
        $button = Wait-For $app 'the empty window Open button' { Get-VisibleControl $window $openButton }
        Assert-That ([EasyMarkdownNativeChecks]::ClassName($button) -eq 'Button') 'The Open entry must be a native button.'
        Assert-That ([EasyMarkdownNativeChecks]::GetDlgItem($window, $sourceControl) -eq [IntPtr]::Zero) 'The empty window created a source editor.'

        [EasyMarkdownNativeChecks]::Post($button, $buttonClick, 0, [IntPtr]::Zero)
        $dialog = Wait-ForWindow $app $dialogClass $openCaption
        [EasyMarkdownNativeChecks]::Post($dialog, $wmClose, 0, [IntPtr]::Zero)
        [void] (Wait-For $app 'the Open dialog to close' { -not [EasyMarkdownNativeChecks]::IsWindow($dialog) })
        Assert-That ([EasyMarkdownNativeChecks]::GetDlgItem($window, $sourceControl) -eq [IntPtr]::Zero) 'Canceling Open created a source editor.'

        [EasyMarkdownNativeChecks]::DropFile($window, $Path)
        $editor = Wait-ForDocument $app $window $Path
        Assert-EditorText $editor $Source
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $closeDocument, [IntPtr]::Zero)
        $button = Wait-For $app 'the empty window after closing the dropped file' {
            if ([EasyMarkdownNativeChecks]::GetDlgItem($window, $sourceControl) -eq [IntPtr]::Zero) {
                Get-VisibleControl $window $openButton
            }
        }
        [EasyMarkdownNativeChecks]::Post($button, $buttonClick, 0, [IntPtr]::Zero)
        $dialog = Wait-ForWindow $app $dialogClass $openCaption
        Choose-FileInDialog $app $dialog $Path
        $editor = Wait-ForDocument $app $window $Path
        Assert-EditorText $editor $Source
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
        Write-Output 'Passed empty window, file picker cancellation and document open from a file drop and the native picker.'
    }
    finally { Dispose-TestApp $app }
}

function Test-EditAndSave([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Editor,
                          [string] $Path, [string] $Source, [Text.UTF8Encoding] $Codec) {
    $end = [Text.Encoding]::UTF8.GetByteCount($Source)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciGoToPosition, $end, 0)
    Assert-EditorText $Editor $Source

    [void] [EasyMarkdownNativeChecks]::Send($Window, $wmCommand, $toggleEditor, 0)
    Assert-That ((Get-VisibleControl $Window $sourceControl) -eq $Editor) 'Toggling edit mode rebuilt the editor.'
    Assert-That ([EasyMarkdownNativeChecks]::Send($Editor, $sciGetReadOnly, 0, 0) -eq 0) 'The Edit command left the source read-only.'
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $wmChar, 0x21, 1)
    Assert-EditorText $Editor ($Source + '!')
    Assert-That (Test-IsModified $Window $Editor) 'Typing did not mark the document as modified.'

    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciUndo, 0, 0)
    Assert-EditorText $Editor $Source
    Assert-That (-not (Test-IsModified $Window $Editor)) 'Undo to the saved contents left the document modified.'

    # Scintilla uses this same command for its Ctrl+A key binding.
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciSelectAll, 0, 0)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $wmChar, 0x7A, 1)
    Assert-EditorText $Editor 'z'
    Assert-That (Test-IsModified $Window $Editor) 'Replacing the selected document did not mark it as modified.'
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciUndo, 0, 0)
    Assert-EditorText $Editor $Source
    Assert-That (-not (Test-IsModified $Window $Editor)) 'Undo after full replacement did not restore the saved document.'

    [void] [EasyMarkdownNativeChecks]::Send($Window, $wmCommand, $toggleEditor, 0)
    Assert-That ((Get-VisibleControl $Window $sourceControl) -eq $Editor) 'Returning to read-only mode rebuilt the editor.'
    Assert-That ([EasyMarkdownNativeChecks]::Send($Editor, $sciGetReadOnly, 0, 0) -eq 1) 'The source did not return to read-only mode.'
    [void] [EasyMarkdownNativeChecks]::Send($Window, $wmCommand, $toggleEditor, 0)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciGoToPosition, $end, 0)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciNewLine, 0, 0)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $wmChar, 0x78, 1)
    $saved = $Source + "`r`nx"
    Assert-EditorText $Editor $saved
    Assert-That (Test-IsModified $Window $Editor) 'The second edit did not mark the document as modified.'
    [EasyMarkdownNativeChecks]::Post($Window, $wmCommand, $save, [IntPtr]::Zero)
    [void] (Wait-For $App 'the saved title' {
        -not [EasyMarkdownNativeChecks]::Caption($Window).StartsWith('* ', [StringComparison]::Ordinal)
    })
    Assert-That (-not (Test-IsModified $Window $Editor)) 'Saving did not mark the current text as saved.'
    Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($saved))
    return $saved
}

function Choose-ReloadConfirmation([Diagnostics.Process] $App, [int] $Choice) {
    $dialog = Wait-ForWindow $App $dialogClass $reloadCaption
    [EasyMarkdownNativeChecks]::Post($dialog, $taskDialogClickButton, $Choice, [IntPtr]::Zero)
    [void] (Wait-For $App 'the reload confirmation to close' { -not [EasyMarkdownNativeChecks]::IsWindow($dialog) })
}

function Test-ExternalWrite([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Editor,
                            [string] $Path, [string] $Edited, [byte[]] $ExternalBytes) {
    [IO.File]::WriteAllBytes($Path, $ExternalBytes)
    Choose-ReloadConfirmation $App $noButton
    [void] (Wait-For $App 'the external change notice' { Get-VisibleControl $Window $externalNotice })
    $status = Wait-For $App 'the main document statistics bar' { Get-VisibleControl $Window 215 }
    $total = [EasyMarkdownNativeChecks]::Caption((Get-VisibleControl $status 216))
    Assert-That ($total.Length -gt 0) 'The main document total is empty.'
    $previewCaption = -join [char[]](0x5916, 0x90E8, 0x7248, 0x672C)
    $previewCaption += ' ' + [char]0x2014 + ' ' + [IO.Path]::GetFileName($Path)
    Click-Control $App $Window 226 'the external version preview button'
    $preview = Wait-ForWindow $App $dialogClass $previewCaption
    $view = Wait-For $App 'the external read-only source' { Get-VisibleControl $preview 4521 }
    Assert-That ([EasyMarkdownNativeChecks]::Send($view, $sciGetReadOnly, 0, 0) -eq 1) 'The external snapshot was editable.'
    Assert-EditorText $view ([IO.File]::ReadAllText($Path))
    [void] [EasyMarkdownNativeChecks]::Send($view, $sciSelectAll, 0, 0)
    [EasyMarkdownNativeChecks]::Post($preview, $wmClose, 0, [IntPtr]::Zero)
    [void] (Wait-For $App 'the external preview to close' { -not [EasyMarkdownNativeChecks]::IsWindow($preview) })
    Assert-That ([EasyMarkdownNativeChecks]::Caption((Get-VisibleControl $status 216)) -ceq $total) 'The preview changed the main document statistics.'
    Assert-EditorText $Editor $Edited
    [EasyMarkdownNativeChecks]::Post($Window, $wmCommand, $save, [IntPtr]::Zero)
    $dialog = Wait-ForWindow $App $dialogClass $saveFailedCaption
    Assert-FileBytes $Path $ExternalBytes
    Assert-EditorText $Editor $Edited
    Assert-That (Test-IsModified $Window $Editor) 'A failed save cleared the pending edit.'
    [EasyMarkdownNativeChecks]::Post($dialog, $wmClose, 0, [IntPtr]::Zero)
    [void] (Wait-For $App 'the Save error to close' { -not [EasyMarkdownNativeChecks]::IsWindow($dialog) })
}

function Test-SaveAs([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Editor,
                     [string] $Path, [byte[]] $Expected) {
    [EasyMarkdownNativeChecks]::Post($Window, $wmCommand, $saveAs, [IntPtr]::Zero)
    $dialog = Wait-ForWindow $App $dialogClass $saveAsCaption
    Choose-FileInDialog $App $dialog $Path
    $fileName = [IO.Path]::GetFileName($Path)
    [void] (Wait-For $App 'the saved copy title' {
        $caption = [EasyMarkdownNativeChecks]::Caption($Window)
        $caption.Contains($fileName) -and -not $caption.StartsWith('* ', [StringComparison]::Ordinal)
    })
    Assert-That (-not (Test-IsModified $Window $Editor)) 'Save As did not update the current document save point.'
    Assert-FileBytes $Path $Expected
}

function Test-DeclineReplacement([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Editor,
                                 [string] $Path, [string] $Edited) {
    [byte[]] $protected = [Text.Encoding]::UTF8.GetBytes('Keep this existing file.')
    [IO.File]::WriteAllBytes($Path, $protected)
    $title = [EasyMarkdownNativeChecks]::Caption($Window)
    [EasyMarkdownNativeChecks]::Post($Window, $wmCommand, $saveAs, [IntPtr]::Zero)
    $picker = Wait-ForWindow $App $dialogClass $saveAsCaption
    Choose-FileInDialog $App $picker $Path
    Choose-Confirmation $App $replaceCaption $noButton
    Assert-That ([EasyMarkdownNativeChecks]::Caption($Window) -ceq $title) 'Declining replacement changed the current file.'
    Assert-That (Test-IsModified $Window $Editor) 'Declining replacement cleared the pending edit.'
    Assert-EditorText $Editor $Edited
    Assert-FileBytes $Path $protected
}

function Test-ReloadExternal([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Editor,
                             [string] $Path, [string] $Saved, [string] $External) {
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $wmChar, 0x21, 1)
    Assert-That (Test-IsModified $Window $Editor) 'The document must have an unsaved edit before reload.'
    [IO.File]::WriteAllText($Path, $External, [Text.UTF8Encoding]::new($true, $true))

    Choose-ReloadConfirmation $App $noButton
    Assert-That (Test-IsModified $Window $Editor) 'Canceling reload cleared the pending edit.'
    Assert-EditorText $Editor ($Saved + '!')

    Click-Control $App $Window $reloadButton 'the external change Reload button'
    Choose-ReloadConfirmation $App $yesButton
    $reloaded = Wait-For $App 'the reloaded source view' {
        $caption = [EasyMarkdownNativeChecks]::Caption($Window)
        if (-not $caption.StartsWith('* ', [StringComparison]::Ordinal) -and
            -not (Get-VisibleControl $Window $externalNotice)) {
            Get-VisibleControl $Window $sourceControl
        }
    }
    Assert-That ([EasyMarkdownNativeChecks]::Send($reloaded, $sciGetReadOnly, 0, 0) -eq 0) 'Reloading left edit mode.'
    Assert-That (-not (Test-IsModified $Window $reloaded)) 'The reloaded document is marked modified.'
    Assert-EditorText $reloaded $External
    return $reloaded
}

function Assert-NoReloadPrompt([Diagnostics.Process] $App, [string] $Reason) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($clock.ElapsedMilliseconds -lt 1700) {
        Assert-That (-not $App.HasExited) 'The application stopped while watching for a reload prompt.'
        $dialog = [EasyMarkdownNativeChecks]::FindWindow($App.Id, $dialogClass, $reloadCaption)
        Assert-That ($dialog -eq [IntPtr]::Zero) "Unexpected reload prompt $Reason."
        Start-Sleep -Milliseconds 50
    }
}

function Wait-ForSourceWindow([Diagnostics.Process] $App, [string] $Path) {
    $name = [IO.Path]::GetFileName($Path)
    Wait-For $App "the selected tab for '$name'" {
        $window = [EasyMarkdownNativeChecks]::FindWindow($App.Id, $mainClass, '')
        if ($window -ne [IntPtr]::Zero -and [EasyMarkdownNativeChecks]::Caption($window).Contains($name) -and
            (Get-VisibleControl $window $sourceControl)) { $window }
    }
}

function Assert-ExternalDeclinePreservesEditor([IntPtr] $Window, [IntPtr] $Editor, [string] $Text,
                                               [long] $FirstLine) {
    Assert-That ((Get-VisibleControl $Window $sourceControl) -eq $Editor) 'Declining reload rebuilt the editor.'
    Assert-EditorText $Editor $Text
    Assert-That (Test-IsModified $Window $Editor) 'Declining reload cleared the pending edit.'
    Assert-That ([EasyMarkdownNativeChecks]::Send($Editor, $sciGetAnchor, 0, 0) -eq 248 -and
        [EasyMarkdownNativeChecks]::Send($Editor, $sciGetCurrentPosition, 0, 0) -eq 253) 'Declining reload changed the selection.'
    Assert-That ([EasyMarkdownNativeChecks]::Send($Editor, $sciGetFirstVisibleLine, 0, 0) -eq $FirstLine) 'Declining reload moved the viewport.'
    Assert-That ([EasyMarkdownNativeChecks]::Send($Editor, $sciCanUndo, 0, 0) -eq 1) 'Declining reload cleared Undo.'
}

function Test-ExternalReloadOnTabSelection([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Neighbor,
                                           [IntPtr] $Editor, [string] $Path, [string] $Source, [Text.UTF8Encoding] $Codec) {
    $previousTab = 1022
    $nextTab = 1021
    [void] [EasyMarkdownNativeChecks]::Send($Window, $wmCommand, $toggleEditor, 0)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciGoToPosition, $Codec.GetByteCount($Source), 0)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $wmChar, 0x21, 1)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciSetSelection, 248, 253)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciSetFirstVisibleLine, 23, 0)
    $firstLine = [EasyMarkdownNativeChecks]::Send($Editor, $sciGetFirstVisibleLine, 0, 0)

    [EasyMarkdownNativeChecks]::Post($Window, $wmCommand, $nextTab, [IntPtr]::Zero)
    [void] (Wait-For $App 'the modified tab to become hidden' { -not [EasyMarkdownNativeChecks]::IsWindowVisible($Window) })
    [IO.File]::WriteAllText($Path, 'First external version.', $Codec)
    Assert-NoReloadPrompt $App 'on a hidden tab'
    [EasyMarkdownNativeChecks]::Post($Neighbor, $wmCommand, $previousTab, [IntPtr]::Zero)
    [void] (Wait-ForWindow $App $dialogClass $reloadCaption)
    $newVersion = 'Another version saved while the prompt was visible.'
    [IO.File]::WriteAllText($Path, $newVersion, $Codec)
    Choose-ReloadConfirmation $App $noButton
    Choose-ReloadConfirmation $App $noButton
    Assert-ExternalDeclinePreservesEditor $Window $Editor ($Source + '!') $firstLine
    Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($newVersion))

    [IO.File]::SetLastWriteTimeUtc($Path, [DateTime]::UtcNow.AddSeconds(5))
    Assert-NoReloadPrompt $App 'after only the timestamp changed'
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciUndo, 0, 0)
    Assert-EditorText $Editor $Source
    Assert-That (-not (Test-IsModified $Window $Editor)) 'Undo after declining reload did not reach its save point.'
}

function Test-MissingFileAtReload([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Editor,
                                  [string] $Path, [string] $Source, [Text.UTF8Encoding] $Codec) {
    $wmSysCommand = 0x0112
    $minimize = 0xF020
    $restore = 0xF120
    $reloadFailed = $reloadCaption + (-join [char[]](0x5931, 0x8D25))
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciGoToPosition, $Codec.GetByteCount($Source), 0)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $wmChar, 0x21, 1)
    [EasyMarkdownNativeChecks]::Post($Window, $wmSysCommand, $minimize, [IntPtr]::Zero)
    [void] (Wait-For $App 'the minimized tab' { [EasyMarkdownNativeChecks]::IsIconic($Window) })
    [IO.File]::WriteAllText($Path, 'File removed before reload.', $Codec)
    Assert-NoReloadPrompt $App 'while minimized'
    [EasyMarkdownNativeChecks]::Post($Window, $wmSysCommand, $restore, [IntPtr]::Zero)
    [void] (Wait-ForWindow $App $dialogClass $reloadCaption)
    [IO.File]::Delete($Path)
    Choose-ReloadConfirmation $App $yesButton
    $dialog = Wait-ForWindow $App $dialogClass $reloadFailed
    Assert-EditorText $Editor ($Source + '!')
    Assert-That (Test-IsModified $Window $Editor) 'A missing file discarded the unsaved edit.'
    Assert-That (-not (Test-Path -LiteralPath $Path)) 'A failed reload recreated the missing file.'
    [EasyMarkdownNativeChecks]::Post($dialog, $wmClose, 0, [IntPtr]::Zero)
    [void] (Wait-For $App 'the reload error to close' { -not [EasyMarkdownNativeChecks]::IsWindow($dialog) })
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciUndo, 0, 0)
    Assert-EditorText $Editor $Source
}

function Test-ExternalReloadAfterFilePicker([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Editor,
                                            [string] $Path, [string] $Source, [Text.UTF8Encoding] $Codec) {
    [EasyMarkdownNativeChecks]::Post($Window, $wmCommand, $saveAs, [IntPtr]::Zero)
    $picker = Wait-ForWindow $App $dialogClass $saveAsCaption
    [IO.File]::WriteAllText($Path, 'File restored during Save As.', $Codec)
    Assert-NoReloadPrompt $App 'while the Save As picker is open'
    [EasyMarkdownNativeChecks]::Post($picker, $wmClose, 0, [IntPtr]::Zero)
    [void] (Wait-ForWindow $App $dialogClass $reloadCaption)

    # Send a direct edit notification while the owner is disabled to exercise the stale confirmation guard.
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciGoToPosition, $Codec.GetByteCount($Source), 0)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $wmChar, 0x21, 1)
    Choose-ReloadConfirmation $App $yesButton
    [void] (Wait-ForWindow $App $dialogClass $reloadCaption)
    Assert-EditorText $Editor ($Source + '!')
    Assert-That (Test-IsModified $Window $Editor) 'The stale confirmation discarded the newer edit.'

    $latest = 'Version saved immediately before accepting.'
    [IO.File]::WriteAllText($Path, $latest, $Codec)
    Choose-ReloadConfirmation $App $yesButton
    $current = Wait-For $App 'the newly loaded editor' {
        $control = Get-VisibleControl $Window $sourceControl
        if ($control -and $control -ne $Editor) { $control }
    }
    Assert-EditorText $current $latest
    Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($latest))
    Assert-That (-not (Test-IsModified $Window $current)) 'Loading the latest version marked it modified.'
    return $current
}

function Test-ReloadAfterRestoringWindow([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Editor,
                                          [string] $Path, [Text.UTF8Encoding] $Codec) {
    $wmSysCommand = 0x0112
    $minimize = 0xF020
    $restore = 0xF120
    [IO.File]::WriteAllText($Path, 'The first accepted version.', $Codec)
    $prompt = Wait-ForWindow $App $dialogClass $reloadCaption
    [void] (Wait-For $App 'the reload prompt disabling its owner' { -not [EasyMarkdownNativeChecks]::IsWindowEnabled($Window) })
    [EasyMarkdownNativeChecks]::Post($prompt, $taskDialogClickButton, $yesButton, [IntPtr]::Zero)
    [EasyMarkdownNativeChecks]::Post($Window, $wmSysCommand, $minimize, [IntPtr]::Zero)
    [void] (Wait-For $App 'the confirmed reload owner becoming minimized' { [EasyMarkdownNativeChecks]::IsIconic($Window) })
    Assert-NoReloadPrompt $App 'after minimizing the confirmed reload owner'

    $latest = 'A more recent version saved while the document was minimized.'
    [IO.File]::WriteAllText($Path, $latest, $Codec)
    [EasyMarkdownNativeChecks]::Post($Window, $wmSysCommand, $restore, [IntPtr]::Zero)
    $current = Wait-For $App 'the reloaded pane after restoring the window' {
        $control = Get-VisibleControl $Window $sourceControl
        if ($control -and $control -ne $Editor) { $control }
    }
    Assert-EditorText $current $latest
    Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($latest))
}

function Test-DeferredExternalReload([string] $Path, [string] $Neighbor, [Text.UTF8Encoding] $Codec) {
    $previousTab = 1022
    $exitAll = 1024
    $source = "A line.`r`n" * 100
    [IO.File]::WriteAllText($Path, $source, $Codec)
    [IO.File]::WriteAllText($Neighbor, 'The neighboring tab.', $Codec)
    $app = Start-TestDocuments @($Path, $Neighbor)
    try {
        $otherWindow = Wait-ForSourceWindow $app $Neighbor
        [EasyMarkdownNativeChecks]::Post($otherWindow, $wmCommand, $previousTab, [IntPtr]::Zero)
        $window = Wait-ForSourceWindow $app $Path
        $editor = Get-VisibleControl $window $sourceControl
        Test-ExternalReloadOnTabSelection $app $window $otherWindow $editor $Path $source $Codec
        Test-MissingFileAtReload $app $window $editor $Path $source $Codec
        $editor = Test-ExternalReloadAfterFilePicker $app $window $editor $Path $source $Codec
        Test-ReloadAfterRestoringWindow $app $window $editor $Path $Codec
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $exitAll, [IntPtr]::Zero)
        Assert-CleanExit $app
    }
    finally { Dispose-TestApp $app }
    Write-Output 'Passed foreground-only external prompts, version-specific decline, failed reload, and loading the latest bytes.'
}

function Test-CloseDocument([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Editor) {
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $wmChar, 0x21, 1)
    Assert-That (Test-IsModified $Window $Editor) 'The document must have an unsaved edit before closing.'
    [EasyMarkdownNativeChecks]::Post($Window, $wmCommand, $closeDocument, [IntPtr]::Zero)
    $prompt = Wait-ForWindow $App $dialogClass $unsavedCaption
    [EasyMarkdownNativeChecks]::Post($prompt, $taskDialogClickButton, $discardChanges, [IntPtr]::Zero)
    [void] (Wait-For $App 'the restored empty window' {
        if ([EasyMarkdownNativeChecks]::GetDlgItem($Window, $sourceControl) -eq [IntPtr]::Zero) {
            Get-VisibleControl $Window $openButton
        }
    })
    [EasyMarkdownNativeChecks]::Post($Window, $wmClose, 0, [IntPtr]::Zero)
    Assert-CleanExit $App
}

function Wait-ForDocument([Diagnostics.Process] $App, [IntPtr] $Window, [string] $Path) {
    $fileName = [IO.Path]::GetFileName($Path)
    $editor = Wait-For $App "the source view for $fileName" {
        if ([EasyMarkdownNativeChecks]::Caption($Window).Contains($fileName)) {
            Get-VisibleControl $Window $sourceControl
        }
    }
    Assert-That ([EasyMarkdownNativeChecks]::ClassName($editor) -eq 'Scintilla') 'The source view is not Scintilla.'
    Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetReadOnly, 0, 0) -eq 1) 'The source opened in edit mode.'
    return $editor
}

function Test-DocumentWindow([string] $Path, [string] $Source, [Text.UTF8Encoding] $Codec) {
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForWindow $app $mainClass ''
        $editor = Wait-ForDocument $app $window $Path
        Assert-EditorText $editor $Source

        $saved = Test-EditAndSave $app $window $editor $Path $Source $Codec
        Write-Output 'Passed command-line open, read-only source, editing, undo and exact-byte save.'

        [void] [EasyMarkdownNativeChecks]::Send($editor, $wmChar, 0x21, 1)
        $edited = $saved + '!'
        $externalBytes = $Codec.GetPreamble() + $Codec.GetBytes('Contents written by another program.')
        Test-ExternalWrite $app $window $editor $Path $edited $externalBytes
        $folder = [IO.Path]::GetDirectoryName($Path)
        $protected = Join-Path $folder 'existing file.md'
        Test-DeclineReplacement $app $window $editor $protected $edited
        $copy = Join-Path $folder 'recovered edits.md'
        $copyBytes = $Codec.GetPreamble() + $Codec.GetBytes($edited)
        Test-SaveAs $app $window $editor $copy $copyBytes
        Assert-FileBytes $Path $externalBytes
        Write-Output 'Passed external change detection, overwrite protection, canceled replacement and Save As recovery.'

        $newContents = "# Reloaded`r`n`r`nUpdated by another program."
        $editor = Test-ReloadExternal $app $window $editor $copy $edited $newContents
        Write-Output 'Passed both reload decisions and preservation of edit mode.'
        Test-CloseDocument $app $window $editor
        Assert-FileBytes $copy ($Codec.GetPreamble() + $Codec.GetBytes($newContents))
        Assert-FileBytes $Path $externalBytes
        Write-Output 'Passed unsaved-close confirmation and editor release.'
    }
    finally { Dispose-TestApp $app }
}

function Wait-ForReader([Diagnostics.Process] $App, [IntPtr] $Window) {
    $reader = Wait-For $App 'the formatted reader' { Get-VisibleControl $Window $readerControl }
    Assert-That ([EasyMarkdownNativeChecks]::ClassName($reader) -eq 'EasyMarkdown.MarkdownReader') 'The document is missing the native reader.'
    return $reader
}

function Test-ReadingWorkspace([string] $Path, [string] $Unicode, [Text.UTF8Encoding] $Codec) {
    $padding = ('A paragraph for scrolling beyond the first screen.' + "`r`n`r`n") * 150
    $source = "# First $Unicode`r`n`r`n> Quote`r`n`r`n- Item`r`n`r`n| A | B |`r`n| - | - |`r`n| a | b |`r`n`r`n" + $padding +
        "## Second $Unicode`r`n`r`nAn **offscreen** result $Unicode`r`n`r`n" + $padding + "# Last`r`n`r`nEnd."
    [IO.File]::WriteAllText($Path, $source, $Codec)
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForWindow $app $mainClass ''
        $reader = Wait-ForReader $app $window
        Assert-That ([EasyMarkdownNativeChecks]::GetDlgItem($window, $sourceControl) -eq [IntPtr]::Zero) 'Default reading created a source editor.'

        if (-not (Get-VisibleControl $window $outlineControl)) {
            [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $showOutline, [IntPtr]::Zero)
        }
        $outline = Wait-For $app 'the heading outline' { Get-VisibleControl $window $outlineControl }
        Assert-That ([EasyMarkdownNativeChecks]::Send($outline, $listGetCount, 0, 0) -eq 3) 'The outline should show all three headings.'
        $top = [EasyMarkdownNativeChecks]::GetScrollPos($reader, $verticalScrollBar)
        [void] [EasyMarkdownNativeChecks]::Send($outline, $listSetSelection, 2, 0)
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $outlineControl -bor $listSelectionChanged, $outline)
        $last = Wait-For $app 'the outline jump beyond the viewport' {
            $value = [EasyMarkdownNativeChecks]::GetScrollPos($reader, $verticalScrollBar)
            if ($value -gt $top) { $value }
        }

        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $showSearch, [IntPtr]::Zero)
        $field = Wait-For $app 'the search field' { Get-VisibleControl $window $searchField }
        [EasyMarkdownNativeChecks]::SetText($field, "offscreen result $Unicode")
        [void] (Wait-For $app 'the search jump to text spanning formatting' {
            $value = [EasyMarkdownNativeChecks]::GetScrollPos($reader, $verticalScrollBar)
            if ($value -gt $top -and $value -lt $last) {
                $count = Get-VisibleControl $window $searchCount
                $count -and [EasyMarkdownNativeChecks]::Caption($count).Contains('1')
            }
        })

        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $fullReading, [IntPtr]::Zero)
        $reader = Wait-ForReader $app $window
        $point = 90 -bor (85 -shl 16)
        [void] [EasyMarkdownNativeChecks]::Send($reader, 0x0201, 1, $point) # WM_LBUTTONDOWN
        [void] [EasyMarkdownNativeChecks]::Send($reader, 0x0202, 0, $point) # WM_LBUTTONUP
        [EasyMarkdownNativeChecks]::Post($reader, $wmChar, 0x21, [IntPtr]::Zero)
        Choose-Confirmation $app $enterEditCaption $cancelDialog
        Assert-That ([EasyMarkdownNativeChecks]::GetDlgItem($window, $sourceControl) -eq [IntPtr]::Zero) 'Canceling the edit prompt changed the view.'
        [EasyMarkdownNativeChecks]::Post($reader, $wmChar, 0x21, [IntPtr]::Zero)
        Choose-Confirmation $app $enterEditCaption $acceptDialog
        $editor = Wait-For $app 'the editable source' { Get-VisibleControl $window $sourceControl }
        Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetReadOnly, 0, 0) -eq 0) 'Edit did not activate.'
        Assert-That ([EasyMarkdownNativeChecks]::GetDlgItem($window, $readerControl) -eq [IntPtr]::Zero) 'Entering Edit retained the reader.'
        Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetLength, 0, 0) -eq $Codec.GetByteCount($source)) 'The key requesting edit modified the source.'
        $prefix = $source.Substring(0, $source.IndexOf('**offscreen**', [StringComparison]::Ordinal))
        $headingOffset = $Codec.GetByteCount($prefix)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciGoToPosition, $headingOffset, 0)
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $reading, [IntPtr]::Zero)
        $reader = Wait-ForReader $app $window
        Assert-That ([EasyMarkdownNativeChecks]::GetDlgItem($window, $sourceControl) -eq [IntPtr]::Zero) 'Reading retained the source editor.'
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $showSource, [IntPtr]::Zero)
        $editor = Wait-ForDocument $app $window $Path
        $position = [EasyMarkdownNativeChecks]::Send($editor, $sciGetCurrentPosition, 0, 0)
        Assert-That ($position -ge $headingOffset -and $position -le ($headingOffset + 2)) 'Reader/editor round trip lost the UTF-8 source position.'
        Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetLength, 0, 0) -eq $Codec.GetByteCount($source)) 'The source changed after switching views.'
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
        Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($source))
        Write-Output 'Passed formatted reading, outline, rendered search and source position round trip.'
    }
    finally { Dispose-TestApp $app }
}

function Test-OversizeReadingFallback([string] $Path, [Text.UTF8Encoding] $Codec) {
    $source = "# Intact`r`n`r`n" + ('x' * 510000) + "`r`nTAIL"
    [IO.File]::WriteAllText($Path, $source, $Codec)
    $limitNotice = 228
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForWindow $app $mainClass ''
        [void] (Wait-ForReader $app $window)
        [void] (Wait-For $app 'the plain text preview limit notice' { Get-VisibleControl $window $limitNotice })
        Assert-That (-not (Get-VisibleControl $window $outlineControl)) 'The oversized preview interpreted the Markdown heading.'
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $showSearch, [IntPtr]::Zero)
        $field = Wait-For $app 'the plain preview search field' { Get-VisibleControl $window $searchField }
        $count = Wait-For $app 'the plain preview search count' { Get-VisibleControl $window $searchCount }
        [EasyMarkdownNativeChecks]::SetText($field, '# Intact')
        [void] (Wait-For $app 'searching the literal Markdown heading' { [EasyMarkdownNativeChecks]::Caption($count) -match '1' })
        [EasyMarkdownNativeChecks]::SetText($field, 'TAIL')
        [void] (Wait-For $app 'the absent tail in the limited preview' { [EasyMarkdownNativeChecks]::Caption($count) -match '0' })
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $showSource, [IntPtr]::Zero)
        $editor = Wait-ForDocument $app $window $Path
        $length = [EasyMarkdownNativeChecks]::Send($editor, $sciGetLength, 0, 0)
        Assert-That ($length -eq $Codec.GetByteCount($source)) 'The oversized source was truncated.'
        Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetByte, $length - 1, 0) -eq [int][char]'L') 'The source lost its last byte.'
        Assert-That (-not (Get-VisibleControl $window $limitNotice)) 'The full source still reports a preview limit.'
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $split, [IntPtr]::Zero)
        [void] (Wait-For $app 'the split pane with limited text' { Get-VisibleControl $window $limitNotice })
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciSelectAll, 0, 0)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $wmChar, [int][char]'a', 0)
        [void] (Wait-For $app 'the restored formatted preview' { -not (Get-VisibleControl $window $limitNotice) })
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciUndo, 0, 0)
        [void] (Wait-For $app 'the limited preview after undo' { Get-VisibleControl $window $limitNotice })
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
        Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($source))
        Write-Output 'Passed bounded plain Markdown preview, literal search, a complete source, and split preview transitions.'
    }
    finally { Dispose-TestApp $app }
}

function Test-MaximumUtf16Document([string] $Path) {
    $character = [char]0x5b57
    $line = ([string]$character * 126) + "`r`n"
    $units = (24MB - 2) / 2
    $lineCount = [int][Math]::Floor($units / $line.Length)
    $text = ($line * $lineCount) + ([string]$character * ($units - $lineCount * $line.Length))
    $encoding = [Text.UnicodeEncoding]::new($true, $true, $true)
    [IO.File]::WriteAllText($Path, $text, $encoding)
    Assert-That ((Get-Item -LiteralPath $Path).Length -eq 24MB) 'The test file is not exactly 24 MiB.'
    $expected = [Text.Encoding]::UTF8.GetByteCount($text)
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForWindow $app $mainClass ''
        [void] (Wait-ForReader $app $window)
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $showSource, [IntPtr]::Zero)
        $editor = Wait-ForDocument $app $window $Path
        Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetLength, 0, 0) -eq $expected) 'A maximum-size UTF-16 file was truncated.'
        $lastByte = [EasyMarkdownNativeChecks]::Send($editor, $sciGetByte, $expected - 1, 0)
        Assert-That (($lastByte -band 255) -eq 0x97) 'The last UTF-8 byte was not loaded.'
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
    }
    finally { Dispose-TestApp $app }
    Write-Output 'Passed opening a complete 24 MiB UTF-16 document with a larger UTF-8 buffer.'
}

function Test-SplitWorkspace([string] $Path, [Text.UTF8Encoding] $Codec) {
    $source = "# Start`r`n`r`nFind this phrase.`r`n`r`n" + ("Content between the chapters.`r`n`r`n" * 180) +
        "# Final chapter`r`n`r`nLast paragraph.`r`n"
    [IO.File]::WriteAllText($Path, $source, $Codec)
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForWindow $app $mainClass ''
        [void] (Wait-ForReader $app $window)
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $split, [IntPtr]::Zero)
        $editor = Wait-For $app 'the split editor' { Get-VisibleControl $window $sourceControl }
        $reader = Wait-ForReader $app $window
        [void] (Wait-For $app 'the split divider' { Get-VisibleControl $window $splitDivider })
        [void] (Wait-For $app 'the Markdown toolbar' { Get-VisibleControl $window $editingToolbar })
        Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetReadOnly, 0, 0) -eq 0) 'The split editor is read-only.'

        $first = $source.IndexOf('Find this phrase', [StringComparison]::Ordinal)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciSetSelection, $first, $first + 'Find this'.Length)
        [void] [EasyMarkdownNativeChecks]::Send($editor, 0x010D, 0, 0) # WM_IME_STARTCOMPOSITION
        try {
            [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $makeBold, 0)
            Assert-That (-not (Test-IsModified $window $editor)) 'The toolbar changed the selection before composition completed.'
        }
        finally { [void] [EasyMarkdownNativeChecks]::Send($editor, 0x010E, 0, 0) } # WM_IME_ENDCOMPOSITION
        $bold = $source.Replace('Find this phrase', '**Find this** phrase')
        [void] (Wait-For $app 'the deferred toolbar command to format the selection' {
            [EasyMarkdownNativeChecks]::Send($editor, $sciGetLength, 0, 0) -eq $Codec.GetByteCount($bold)
        })
        for ($offset = $first; $offset -lt $first + '**Find this**'.Length; $offset++) {
            Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetByte, $offset, 0) -eq [int][char]$bold[$offset]) 'The toolbar changed the selected phrase incorrectly.'
        }
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciUndo, 0, 0)
        Assert-That (-not (Test-IsModified $window $editor)) 'One undo did not undo the toolbar action.'

        [void] [EasyMarkdownNativeChecks]::Send($editor, 0x010D, 0, 0)
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $makeBold, 0)
        [void] [EasyMarkdownNativeChecks]::Send($editor, 0x010D, 0, 0)
        [void] [EasyMarkdownNativeChecks]::Send($editor, 0x010E, 0, 0)
        Start-Sleep -Milliseconds 150
        Assert-That (-not (Test-IsModified $window $editor)) 'A command from an earlier composition changed the new selection.'

        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciSetFirstVisibleLine, 220, 0)
        [void] (Wait-For $app 'the reader following the source scroll' {
            $view = Get-VisibleControl $window $readerControl
            $view -and [EasyMarkdownNativeChecks]::GetScrollPos($view, $verticalScrollBar) -gt 20
        })
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $toggleSync, 0)
        $reader = Wait-ForReader $app $window
        $previewPosition = [EasyMarkdownNativeChecks]::GetScrollPos($reader, $verticalScrollBar)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciSetFirstVisibleLine, 0, 0)
        Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetFirstVisibleLine, 0, 0) -eq 0) 'The source did not scroll.'
        Assert-That ([EasyMarkdownNativeChecks]::GetScrollPos($reader, $verticalScrollBar) -eq $previewPosition) 'Scrolling still synchronized after being disabled.'
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
        Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($source))
        Write-Output 'Passed split panes, formatting toolbar, grouped undo and scroll synchronization.'
    }
    finally { Dispose-TestApp $app }
}

function Test-ConfigurationFormatting([string] $Path, [string] $Unicode, [Text.UTF8Encoding] $Codec) {
    $source = '{"name":"' + $Unicode + '",' + "`r`n" + '"items":[1,2]}'
    [IO.File]::WriteAllText($Path, $source, $Codec)
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForWindow $app $mainClass ''
        $editor = Wait-ForDocument $app $window $Path
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $toggleEditor, 0)
        $toolbar = Wait-For $app 'the configuration toolbar' { Get-VisibleControl $window $editingToolbar }
        $wmImeStartComposition = 0x010D
        $wmImeEndComposition = 0x010E
        $toolbarIsButtonEnabled = 0x0409
        $sciGetAnchorPosition = 2009
        $selectionStart = $Codec.GetByteCount('{"name":"')
        $selectionSize = $Codec.GetByteCount($Unicode)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $wmImeStartComposition, 0, 0)
        try {
            [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $formatJsonXml, 0)
            Assert-That ([EasyMarkdownNativeChecks]::Send($toolbar, $toolbarIsButtonEnabled, $formatJsonXml, 0) -ne 0) 'Formatting was queued during an active IME composition.'
            Assert-EditorText $editor $source
        }
        finally { [void] [EasyMarkdownNativeChecks]::Send($editor, $wmImeEndComposition, 0, 0) }

        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciSetSelection, $selectionStart, $selectionStart + $selectionSize)
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $formatJsonXml, 0)
        [void] (Wait-For $app 'the background formatting to apply to the editor' { Test-IsModified $window $editor })
        $formattedPrefix = "{`r`n  " + '"name" : "'
        $expectedCaret = $Codec.GetByteCount($formattedPrefix) + $selectionSize
        Assert-That ([EasyMarkdownNativeChecks]::Send($editor, $sciGetCurrentPosition, 0, 0) -eq $expectedCaret -and
            [EasyMarkdownNativeChecks]::Send($editor, $sciGetAnchorPosition, 0, 0) -eq ($expectedCaret - $selectionSize)) 'Formatting did not preserve the Unicode selection.'
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciUndo, 0, 0)
        Assert-EditorText $editor $source
        Assert-That (-not (Test-IsModified $window $editor)) 'One undo did not undo the entire format action.'
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $formatJsonXml, 0)
        [void] (Wait-For $app 'the second format to finish before saving' { Test-IsModified $window $editor })
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $save, 0)
        $formatted = [IO.File]::ReadAllText($Path)
        Assert-That ($formatted.Contains($Unicode) -and $formatted.Contains("`r`n  ")) 'The saved formatting lost text or CRLF indentation.'
        Assert-That (-not $formatted.Replace("`r`n", '').Contains("`n")) 'The formatted configuration changed the newline style.'
        Assert-That (($formatted | ConvertFrom-Json).items.Length -eq 2) 'The formatted configuration changed its meaning.'
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
        Write-Output 'Passed background configuration formatting, IME protection, Unicode selection, grouped undo and CRLF save.'
    }
    finally { Dispose-TestApp $app }
}

function Set-AccessibleSearchText([IntPtr] $Control, [string] $Name, [string] $Text) {
    $element = [System.Windows.Automation.AutomationElement]::FromHandle($Control)
    Assert-That ($element.Current.Name -ceq $Name -and
        $element.Current.ControlType -eq [System.Windows.Automation.ControlType]::Edit) 'The search field has the wrong accessible name or role.'
    $value = $element.GetCurrentPattern([System.Windows.Automation.ValuePattern]::Pattern)
    Assert-That (-not $value.Current.IsReadOnly) 'The search field is read-only to assistive technology.'
    $value.SetValue($Text)
    Assert-That ($value.Current.Value -ceq $Text) 'The search field did not expose its new value.'
}

function Test-Replace([string] $Path, [string] $Replacement, [Text.UTF8Encoding] $Codec) {
    Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
    $source = "# word Word`r`n`r`nWORD`r`n"
    [IO.File]::WriteAllText($Path, $source, $Codec)
    $app = Start-TestApp $Path
    try {
        $window = Wait-ForWindow $app $mainClass ''
        [void] (Wait-ForReader $app $window)
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $showSearch, [IntPtr]::Zero)
        $field = Wait-For $app 'the rendered search field' { Get-VisibleControl $window $searchField }
        $findName = -join [char[]](0x5728, 0x6587, 0x6863, 0x4E2D, 0x67E5, 0x627E)
        Set-AccessibleSearchText $field $findName 'word'
        [void] (Wait-For $app 'three rendered matches' {
            $count = Get-VisibleControl $window $searchCount
            $count -and [EasyMarkdownNativeChecks]::Caption($count).Contains('3')
        })
        Click-Control $app $window 219 'Replace from rendered search'
        $replacementField = Wait-For $app 'the replacement field' { Get-VisibleControl $window 223 }
        $editor = Wait-For $app 'the editable source' { Get-VisibleControl $window $sourceControl }
        $replaceName = -join [char[]](0x66FF, 0x6362, 0x4E3A)
        Set-AccessibleSearchText $replacementField $replaceName $Replacement
        $wmKeyDown = 0x0100
        $wmImeStartComposition = 0x010D
        $wmImeEndComposition = 0x010E
        $enter = 0x0D
        $escape = 0x1B
        [void] [EasyMarkdownNativeChecks]::Send($replacementField, $wmImeStartComposition, 0, 0)
        try {
            [EasyMarkdownNativeChecks]::Post($replacementField, $wmKeyDown, $enter, [IntPtr]1)
            [EasyMarkdownNativeChecks]::Post($replacementField, $wmKeyDown, $escape, [IntPtr]1)
            $elapsed = [Diagnostics.Stopwatch]::StartNew()
            do {
                Assert-That (-not (Test-IsModified $window $editor)) 'Enter replaced text during composition.'
                Assert-That ((Get-VisibleControl $window 223) -eq $replacementField) 'Escape closed the replacement field during composition.'
                Start-Sleep -Milliseconds 25
            } while ($elapsed.ElapsedMilliseconds -lt 250)
        }
        finally { [void] [EasyMarkdownNativeChecks]::Send($replacementField, $wmImeEndComposition, 0, 0) }
        [EasyMarkdownNativeChecks]::Post($replacementField, $wmKeyDown, $enter, [IntPtr]1)
        $once = "# $Replacement Word`r`n`r`nWORD`r`n"
        [void] (Wait-For $app 'the first replacement' {
            [EasyMarkdownNativeChecks]::Send($editor, $sciGetLength, 0, 0) -eq $Codec.GetByteCount($once)
        })
        Assert-EditorText $editor $once
        Click-Control $app $window 225 'Replace All'
        $all = "# $Replacement $Replacement`r`n`r`n$Replacement`r`n"
        [void] (Wait-For $app 'all replacements' {
            [EasyMarkdownNativeChecks]::Send($editor, $sciGetLength, 0, 0) -eq $Codec.GetByteCount($all)
        })
        Assert-EditorText $editor $all
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciUndo, 0, 0)
        Assert-EditorText $editor $once
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciUndo, 0, 0)
        Assert-EditorText $editor $source
        Assert-That (-not (Test-IsModified $window $editor)) 'Undo did not restore the save point.'
        [EasyMarkdownNativeChecks]::Post($replacementField, $wmKeyDown, $escape, [IntPtr]1)
        [void] (Wait-For $app 'the replacement field to close after composition' { -not (Get-VisibleControl $window 223) })
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
        Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($source))
        Write-Output 'Passed accessible fields, rendered find, IME key routing, Unicode replacement, Replace All, and grouped undo.'
    }
    finally { Dispose-TestApp $app }
}

function Test-SettingsWithDocumentOpen([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Editor,
                                       [IntPtr] $Reader, [string] $Source) {
    $marginWidth = 2243
    $styleFontSize = 2485
    $styleBackground = 2482
    $defaultStyle = 32
    $settingsCommand = 1019
    $comboSelection = 0x014E
    $buttonSetCheck = 0x00F1
    $darkBackground = 26 + (29 -shl 8) + (35 -shl 16)
    $status = Wait-For $App 'the document statistics bar' { Get-VisibleControl $Window 215 }
    Assert-That ([EasyMarkdownNativeChecks]::Send($Editor, $marginWidth, 0, 0) -gt 0) 'The document should initially show line numbers.'
    Assert-That ($null -ne (Get-VisibleControl $status 216)) 'The document total is missing from the statistics bar.'
    [void] [EasyMarkdownNativeChecks]::Send($Editor, 0x0007, 0, 0)
    [void] [EasyMarkdownNativeChecks]::Send($Editor, $sciSetSelection, 2, 11)
    [void] (Wait-For $App 'statistics for the nine selected characters' {
        $label = Get-VisibleControl $status 217
        $label -and [EasyMarkdownNativeChecks]::Caption($label).Contains('9 ')
    })

    $settingsCaption = -join [char[]](0x8BBE, 0x7F6E)
    [EasyMarkdownNativeChecks]::Post($Window, $wmCommand, $settingsCommand, [IntPtr]::Zero)
    $dialog = Wait-ForWindow $App $dialogClass $settingsCaption
    foreach ($setting in @(@(4401, 2), @(4403, 0), @(4404, 8), @(4405, 7))) {
        $control = Get-VisibleControl $dialog ($setting[0])
        Assert-That ($null -ne $control) "Settings control $($setting[0]) is missing."
        [void] [EasyMarkdownNativeChecks]::Send($control, $comboSelection, $setting[1], 0)
    }
    $lineNumbers = Get-VisibleControl $dialog 4406
    Assert-That ($null -ne $lineNumbers) 'The line numbers setting is missing.'
    [void] [EasyMarkdownNativeChecks]::Send($lineNumbers, $buttonSetCheck, 0, 0)
    Click-Control $App $dialog $acceptDialog 'apply the display settings'
    [void] (Wait-For $App 'display preferences on the currently open editor' {
        [EasyMarkdownNativeChecks]::Send($Editor, $marginWidth, 0, 0) -eq 0 -and
        [EasyMarkdownNativeChecks]::Send($Editor, $styleFontSize, $defaultStyle, 0) -eq 18
    })
    Assert-That ((Get-VisibleControl $Window $sourceControl) -eq $Editor -and
        (Get-VisibleControl $Window $readerControl) -eq $Reader) 'Applying settings replaced an open pane.'
    Assert-That ([EasyMarkdownNativeChecks]::Send($Editor, $sciGetAnchor, 0, 0) -eq 2 -and
        [EasyMarkdownNativeChecks]::Send($Editor, $sciGetCurrentPosition, 0, 0) -eq 11) 'Applying settings changed the source selection.'
    $preferences = [IO.File]::ReadAllLines($testPreferences)
    Assert-That ($preferences -contains 'reader-width=660' -and $preferences -contains 'reader-font-size=20' -and
        $preferences -contains 'appearance=dark') 'The reader display settings were not persisted.'
    Add-Type -AssemblyName System.Windows.Forms
    if (-not [System.Windows.Forms.SystemInformation]::HighContrast) {
        Assert-That ([EasyMarkdownNativeChecks]::Send($Editor, $styleBackground, $defaultStyle, 0) -eq $darkBackground) 'The editor did not apply the dark palette.'
    }
    Assert-EditorText $Editor $Source
}

function Initialize-AppearancePixels {
    Add-Type -AssemblyName System.Drawing
    Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;

public static class EasyMarkdownAppearancePixels
{
    [StructLayout(LayoutKind.Sequential)]
    private struct Rect { public int Left, Top, Right, Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    private struct Point { public int X, Y; }

    [DllImport("user32.dll")]
    private static extern bool GetClientRect(IntPtr window, out Rect bounds);

    [DllImport("user32.dll")]
    private static extern bool GetWindowRect(IntPtr window, out Rect bounds);

    [DllImport("user32.dll")]
    private static extern bool ScreenToClient(IntPtr window, ref Point position);

    [DllImport("user32.dll")]
    private static extern IntPtr GetAncestor(IntPtr window, uint flags);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool PrintWindow(IntPtr window, IntPtr dc, uint flags);

    [DllImport("user32.dll")]
    private static extern bool RedrawWindow(IntPtr window, IntPtr rect, IntPtr region, uint flags);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassName(IntPtr window, StringBuilder text, int capacity);

    public static Color Sample(IntPtr window, int xPercent, int yPercent, IntPtr toolbarRow) {
        Rect bounds;
        if (!GetClientRect(window, out bounds) || bounds.Right <= 0 || bounds.Bottom <= 0)
            throw new InvalidOperationException("The sampled window has no client area.");
        int x = bounds.Right * xPercent / 100;
        int y = bounds.Bottom * yPercent / 100;
        if (toolbarRow != IntPtr.Zero) {
            Rect row;
            if (!GetWindowRect(toolbarRow, out row)) throw new InvalidOperationException("Could not locate the workspace toolbar row.");
            var center = new Point { Y = row.Top + (row.Bottom - row.Top) / 2 };
            if (!ScreenToClient(window, ref center)) throw new InvalidOperationException("Could not map the workspace toolbar row.");
            y = center.Y;
        }

        const uint root = 2, clientOnly = 1, renderFullContent = 2;
        var flags = GetAncestor(window, root) == window ? clientOnly : clientOnly | renderFullContent;
        int error = 0;
        using (var bitmap = new Bitmap(bounds.Right, bounds.Bottom)) {
            for (int attempt = 0; attempt < 10; ++attempt) {
                RedrawWindow(window, IntPtr.Zero, IntPtr.Zero, 0x0105); // RDW_UPDATENOW | RDW_ERASE | RDW_INVALIDATE
                using (var graphics = Graphics.FromImage(bitmap)) {
                    graphics.Clear(Color.Magenta);
                    var dc = graphics.GetHdc();
                    try { error = PrintWindow(window, dc, flags) ? 0 : Marshal.GetLastWin32Error(); }
                    finally { graphics.ReleaseHdc(dc); }
                }
                var pixel = bitmap.GetPixel(x, y);
                // The isolated desktop can return an empty black composition frame before a child is painted.
                if (pixel.ToArgb() != Color.Magenta.ToArgb() && pixel.ToArgb() != Color.Black.ToArgb()) return pixel;
                Thread.Sleep(30);
            }
        }
        var type = new StringBuilder(128);
        GetClassName(window, type, type.Capacity);
        throw new InvalidOperationException("Could not render the sampled " + type + " window (" + error + ").");
    }
}
'@
}

function Test-WindowAppearance([string] $Path, [Text.UTF8Encoding] $Codec) {
    Add-Type -AssemblyName System.Windows.Forms
    if ([System.Windows.Forms.SystemInformation]::HighContrast) {
        Write-Output 'Skipped light and dark surface sampling because Windows high contrast is active.'
        return
    }
    Initialize-WindowGeometry
    Initialize-AppearancePixels
    $originalPreferences = [IO.File]::ReadAllBytes($testPreferences)
    [IO.File]::WriteAllText($Path, "# Appearance`r`n`r`nBody", $Codec)
    $dpiContext = [EasyMarkdownToolbarGeometry]::SetThreadDpiAwarenessContext([IntPtr](-4)) # Per-Monitor V2
    $app = $null
    try {
        Assert-That ($dpiContext -ne [IntPtr]::Zero) 'The appearance test could not use physical window coordinates.'
        [IO.File]::WriteAllText($testPreferences, "version=1`nlanguage=zh-Hans`nappearance=light`n", [Text.UTF8Encoding]::new($false))
        $app = Start-TestApp $Path
        $window = Wait-ForWindow $app $mainClass ''
        [void] (Wait-ForReader $app $window)
        if (-not (Get-VisibleControl $window $outlineControl)) {
            [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $showOutline, [IntPtr]::Zero)
        }
        $outline = Wait-For $app 'the outline pane' { Get-VisibleControl $window $outlineControl }
        $findButton = Wait-For $app 'the workspace Find button' { Get-VisibleControl $window 230 }
        $editButton = Wait-For $app 'the workspace Edit button' { Get-VisibleControl $window 231 }
        Click-Control $app $window 230 'open the Find bar'
        $findInput = Wait-For $app 'the empty Find field' { Get-VisibleControl $window $searchField }
        $settingsCaption = -join [char[]](0x8BBE, 0x7F6E)
        $associationCaption = -join [char[]](0x9ED8, 0x8BA4, 0x7F16, 0x8F91, 0x5668)
        $aboutCaption = (-join [char[]](0x5173, 0x4E8E)) + ' EasyMarkdown'

        foreach ($stage in @('light', 'dark', 'restored light')) {
            # Use an empty area on each surface so the test does not depend on font rasterization.
            $samples = [ordered]@{
                'workspace background' = [EasyMarkdownAppearancePixels]::Sample($window, 90, 0, $findButton)
                'workspace Edit button' = [EasyMarkdownAppearancePixels]::Sample($editButton, 65, 75, [IntPtr]::Zero)
                'outline' = [EasyMarkdownAppearancePixels]::Sample($outline, 60, 75, [IntPtr]::Zero)
                'Find field' = [EasyMarkdownAppearancePixels]::Sample($findInput, 75, 50, [IntPtr]::Zero)
            }
            # Open the real File menu by its mnemonic, including while the dark menu bar is owner-drawn.
            [EasyMarkdownNativeChecks]::Post($window, 0x0112, 0xF100, [IntPtr]([int][char]'f')) # SC_KEYMENU
            $fileMenu = Wait-ForWindow $app '#32768' ''
            [EasyMarkdownNativeChecks]::Post($window, 0x001F, 0, [IntPtr]::Zero) # WM_CANCELMODE
            [void] (Wait-For $app 'the File menu to close' { -not [EasyMarkdownNativeChecks]::IsWindowVisible($fileMenu) })

            [EasyMarkdownNativeChecks]::Post($window, $wmCommand, 1016, [IntPtr]::Zero) # close Find and return focus to the reader
            [void] (Wait-For $app 'the Find bar to hide' { -not (Get-VisibleControl $window $searchField) })
            [EasyMarkdownNativeChecks]::Post($window, $wmCommand, 1015, [IntPtr]::Zero)
            $prompt = Wait-ForWindow $app $dialogClass $enterEditCaption
            $samples['Edit confirmation footer'] = [EasyMarkdownAppearancePixels]::Sample($prompt, 5, 88, [IntPtr]::Zero)
            Click-Control $app $prompt $cancelDialog 'cancel the Edit confirmation'
            [void] (Wait-For $app 'the Edit confirmation to close' { -not [EasyMarkdownNativeChecks]::IsWindow($prompt) })
            Click-Control $app $window 230 'reopen the Find bar'
            [void] (Wait-For $app 'the Find field to return' { Get-VisibleControl $window $searchField })

            [EasyMarkdownNativeChecks]::Post($window, $wmCommand, 1029, [IntPtr]::Zero)
            $about = Wait-ForWindow $app $dialogClass $aboutCaption
            $samples['About background'] = [EasyMarkdownAppearancePixels]::Sample($about, 90, 40, [IntPtr]::Zero)
            [EasyMarkdownNativeChecks]::Post($about, $taskDialogClickButton, $acceptDialog, [IntPtr]::Zero)
            [void] (Wait-For $app 'the About dialog to close' { -not [EasyMarkdownNativeChecks]::IsWindow($about) })

            [EasyMarkdownNativeChecks]::Post($window, $wmCommand, 1020, [IntPtr]::Zero)
            $associations = Wait-ForWindow $app $dialogClass $associationCaption
            $extension = Wait-For $app 'the custom extension field' { Get-VisibleControl $associations 4502 }
            $samples['Default editor background'] = [EasyMarkdownAppearancePixels]::Sample($associations, 97, 2, [IntPtr]::Zero)
            $samples['custom extension field'] = [EasyMarkdownAppearancePixels]::Sample($extension, 90, 75, [IntPtr]::Zero)
            Click-Control $app $associations $cancelDialog 'close Default editor'
            [void] (Wait-For $app 'the Default editor dialog to close' { -not [EasyMarkdownNativeChecks]::IsWindow($associations) })

            [EasyMarkdownNativeChecks]::Post($window, $wmCommand, 1019, [IntPtr]::Zero)
            $dialog = Wait-ForWindow $app $dialogClass $settingsCaption
            $appearance = Wait-For $app 'the appearance selector' { Get-VisibleControl $dialog 4401 }
            $selected = [EasyMarkdownNativeChecks]::Send($appearance, 0x0147, 0, 0) # CB_GETCURSEL
            $dark = $stage -eq 'dark'
            Assert-That ($selected -eq (1 + [int]$dark)) "The appearance selection did not persist as $stage."
            $samples['Settings background'] = [EasyMarkdownAppearancePixels]::Sample($dialog, 97, 2, [IntPtr]::Zero)
            $samples['appearance selector'] = [EasyMarkdownAppearancePixels]::Sample($appearance, 65, 75, [IntPtr]::Zero)
            $mismatches = foreach ($entry in $samples.GetEnumerator()) {
                $pixel = $entry.Value
                if (($pixel.GetBrightness() -lt 0.5) -ne $dark) {
                    '{0} #{1:X2}{2:X2}{3:X2}' -f $entry.Key, $pixel.R, $pixel.G, $pixel.B
                }
            }
            Assert-That (-not $mismatches) "The $stage appearance did not reach these surfaces: $($mismatches -join ', ')."

            if ($stage -eq 'restored light') {
                Click-Control $app $dialog $cancelDialog 'close appearance settings'
            } else {
                [void] [EasyMarkdownNativeChecks]::Send($appearance, 0x014E, (2 - [int]$dark), 0) # CB_SETCURSEL
                Click-Control $app $dialog $acceptDialog 'apply the appearance setting'
            }
            [void] (Wait-For $app 'the appearance dialog to close' { -not [EasyMarkdownNativeChecks]::IsWindow($dialog) })
            [void] [EasyMarkdownNativeChecks]::Send($window, 0, 0, 0)
        }

        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
        Write-Output 'Passed light, dark, and light again in the workspace, outline, Find, Settings, Default editor, and app dialogs.'
    }
    finally {
        if ($dpiContext -ne [IntPtr]::Zero) {
            [void] [EasyMarkdownToolbarGeometry]::SetThreadDpiAwarenessContext($dpiContext)
        }
        if ($app) { Dispose-TestApp $app }
        [IO.File]::WriteAllBytes($testPreferences, $originalPreferences)
    }
}

function Test-SplitReaderStatistics([Diagnostics.Process] $App, [IntPtr] $Window, [IntPtr] $Reader) {
    $status = Wait-For $App 'the split document statistics bar' { Get-VisibleControl $Window 215 }
    $total = [EasyMarkdownNativeChecks]::Caption((Get-VisibleControl $status 216))
    $point = 12 -bor (20 -shl 16)
    [void] [EasyMarkdownNativeChecks]::Send($Reader, 0x0201, 1, $point)
    [void] [EasyMarkdownNativeChecks]::Send($Reader, 0x0202, 0, $point)
    [void] [EasyMarkdownNativeChecks]::Send($Window, $wmCommand, 1036, 0)
    [void] (Wait-For $App 'the visible text selection from the split reader' {
        $selection = Get-VisibleControl $status 217
        $selection -and [EasyMarkdownNativeChecks]::Caption($selection).Contains('25 ')
    })
    Assert-That ([EasyMarkdownNativeChecks]::Caption((Get-VisibleControl $status 216)) -ceq $total) 'Rendered selection changed the source total.'
    [EasyMarkdownNativeChecks]::Post($Reader, 0x0100, 0x27, [IntPtr]::Zero)
    [void] (Wait-For $App 'the cleared reader selection' { -not (Get-VisibleControl $status 217) })
}

function Initialize-WindowGeometry {
    if (-not ('EasyMarkdownToolbarGeometry' -as [type])) {
        Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.Runtime.InteropServices;

public static class EasyMarkdownToolbarGeometry
{
    [StructLayout(LayoutKind.Sequential)]
    public struct Rectangle { public int Left, Top, Right, Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    private struct GuiThreadInfo {
        public uint Size, Flags;
        public IntPtr Active, Focus, Capture, MenuOwner, MoveSize, Caret;
        public Rectangle CaretBounds;
    }

    [DllImport("user32.dll")]
    private static extern bool GetWindowRect(IntPtr window, out Rectangle bounds);

    [DllImport("user32.dll", SetLastError = true)]
    private static extern bool SetWindowPos(IntPtr window, IntPtr after, int x, int y, int width, int height, uint flags);

    [DllImport("user32.dll")]
    public static extern uint GetDpiForWindow(IntPtr window);

    [DllImport("user32.dll")]
    public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr window, IntPtr process);

    [DllImport("user32.dll")]
    private static extern bool GetGUIThreadInfo(uint thread, ref GuiThreadInfo info);

    [DllImport("user32.dll")]
    public static extern bool IsWindowEnabled(IntPtr window);

    public static Rectangle Bounds(IntPtr window) {
        Rectangle result;
        if (!GetWindowRect(window, out result)) throw new InvalidOperationException("Could not read window bounds.");
        return result;
    }

    public static void Narrow(IntPtr window) {
        uint dpi = GetDpiForWindow(window);
        // Resize without moving, changing z-order, or activating the window.
        if (!SetWindowPos(window, IntPtr.Zero, 0, 0, (int)(480 * dpi / 96), (int)(470 * dpi / 96), 0x0016))
            throw new Win32Exception(Marshal.GetLastWin32Error());
    }

    private static GuiThreadInfo ThreadInfo(IntPtr window) {
        var info = new GuiThreadInfo { Size = (uint)Marshal.SizeOf(typeof(GuiThreadInfo)) };
        return GetGUIThreadInfo(GetWindowThreadProcessId(window, IntPtr.Zero), ref info) ? info : new GuiThreadInfo();
    }

    public static IntPtr Focus(IntPtr window) { return ThreadInfo(window).Focus; }
    public static bool HasCapture(IntPtr window) { return ThreadInfo(window).Capture == window; }
}
'@
    }
}

function Get-DividerMousePoint([IntPtr] $Divider, [int] $ScreenX) {
    $clientX = $ScreenX - [EasyMarkdownToolbarGeometry]::Bounds($Divider).Left
    return ($clientX -band 0xFFFF) -bor (16 -shl 16)
}

function Test-DividerGesture([Diagnostics.Process] $App, [IntPtr] $Divider, [IntPtr] $Left, [IntPtr] $Right, [string] $Name,
                             [IntPtr] $SearchWindow = [IntPtr]::Zero) {
    $wmMouseMove = 0x0200
    $wmLeftDown = 0x0201
    $wmLeftUp = 0x0202
    $wmCancelMode = 0x001F
    $guideClass = 'EasyMarkdown.DividerGuide'
    $grabOffset = 2
    $step = [int] ([EasyMarkdownToolbarGeometry]::GetDpiForWindow($Divider) / 6)
    $start = [EasyMarkdownToolbarGeometry]::Bounds($Divider)
    $grab = $start.Left + $grabOffset
    $leftBefore = [EasyMarkdownToolbarGeometry]::Bounds($Left)
    $rightBefore = [EasyMarkdownToolbarGeometry]::Bounds($Right)

    [void] [EasyMarkdownNativeChecks]::Send($Divider, $wmLeftDown, 1, (Get-DividerMousePoint $Divider $grab))
    Assert-That ([EasyMarkdownToolbarGeometry]::HasCapture($Divider)) "The $Name divider did not capture the mouse."
    foreach ($offset in @($step, (-$step), (2 * $step))) {
        [void] [EasyMarkdownNativeChecks]::Send($Divider, $wmMouseMove, 1, (Get-DividerMousePoint $Divider ($grab + $offset)))
        Assert-That ($leftBefore.Equals([EasyMarkdownToolbarGeometry]::Bounds($Left)) -and
            $rightBefore.Equals([EasyMarkdownToolbarGeometry]::Bounds($Right))) "The $Name drag resized a pane before the mouse was released."
        $guide = [EasyMarkdownNativeChecks]::FindWindow($App.Id, $guideClass, '')
        Assert-That ($guide -ne [IntPtr]::Zero) "The $Name drag did not show a guide."
        $bounds = [EasyMarkdownToolbarGeometry]::Bounds($guide)
        $width = $bounds.Right - $bounds.Left
        $center = $start.Left + ($start.Right - $start.Left) / 2 + $offset
        Assert-That ($width -gt 0 -and 10 * $width -lt ($rightBefore.Right - $rightBefore.Left) -and
            [Math]::Abs($bounds.Left + $width / 2 - $center) -le 1) "The $Name guide was too wide or missed the drag position."
    }

    $release = $start.Left + 3 * $step
    [void] [EasyMarkdownNativeChecks]::Send($Divider, $wmLeftUp, 0, (Get-DividerMousePoint $Divider ($release + $grabOffset)))
    $committed = [EasyMarkdownToolbarGeometry]::Bounds($Divider)
    $leftAfter = [EasyMarkdownToolbarGeometry]::Bounds($Left)
    $rightAfter = [EasyMarkdownToolbarGeometry]::Bounds($Right)
    Assert-That ([Math]::Abs($committed.Left - $release) -le 2 -and $leftAfter.Right -eq $committed.Left -and
        $rightAfter.Left -eq $committed.Right) "The $Name divider did not commit both panes at the release position."
    Assert-That (-not [EasyMarkdownToolbarGeometry]::HasCapture($Divider)) "The $Name divider kept mouse capture after release."
    Assert-That ([EasyMarkdownNativeChecks]::FindWindow($App.Id, $guideClass, '') -eq [IntPtr]::Zero) "The $Name guide remained visible after release."

    $cancelGrab = $committed.Left + $grabOffset
    $cancelPosition = $cancelGrab - 2 * $step
    [void] [EasyMarkdownNativeChecks]::Send($Divider, $wmLeftDown, 1, (Get-DividerMousePoint $Divider $cancelGrab))
    Assert-That ([EasyMarkdownToolbarGeometry]::HasCapture($Divider)) "The $Name divider could not start a second drag."
    [void] [EasyMarkdownNativeChecks]::Send($Divider, $wmMouseMove, 1, (Get-DividerMousePoint $Divider $cancelPosition))
    [void] [EasyMarkdownNativeChecks]::Send($Divider, $wmCancelMode, 0, 0)
    Assert-That (-not [EasyMarkdownToolbarGeometry]::HasCapture($Divider)) "Canceling the $Name drag kept mouse capture."
    Assert-That ([EasyMarkdownNativeChecks]::FindWindow($App.Id, $guideClass, '') -eq [IntPtr]::Zero) "Canceling the $Name drag left its guide visible."
    [void] [EasyMarkdownNativeChecks]::Send($Divider, $wmLeftUp, 0, (Get-DividerMousePoint $Divider $cancelPosition))
    Assert-That ($committed.Equals([EasyMarkdownToolbarGeometry]::Bounds($Divider)) -and
        $leftAfter.Equals([EasyMarkdownToolbarGeometry]::Bounds($Left)) -and
        $rightAfter.Equals([EasyMarkdownToolbarGeometry]::Bounds($Right))) "Canceling the $Name drag changed the pane layout."

    if ($SearchWindow -ne [IntPtr]::Zero) {
        [void] [EasyMarkdownNativeChecks]::Send($Divider, $wmLeftDown, 1, (Get-DividerMousePoint $Divider $cancelGrab))
        [void] [EasyMarkdownNativeChecks]::Send($Divider, $wmMouseMove, 1, (Get-DividerMousePoint $Divider $cancelPosition))
        Assert-That ([EasyMarkdownNativeChecks]::FindWindow($App.Id, $guideClass, '') -ne [IntPtr]::Zero) 'The outline drag did not show a guide before opening Find.'
        [void] [EasyMarkdownNativeChecks]::Send($SearchWindow, $wmCommand, ($showSearch -bor 0x10000), 0) # Ctrl+F accelerator
        [void] (Wait-For $App 'the opened Find bar' { Get-VisibleControl $SearchWindow $searchField })
        Assert-That (-not [EasyMarkdownToolbarGeometry]::HasCapture($Divider) -and
            [EasyMarkdownNativeChecks]::FindWindow($App.Id, $guideClass, '') -eq [IntPtr]::Zero) 'Opening Find left the outline drag active.'
        [void] [EasyMarkdownNativeChecks]::Send($Divider, $wmLeftUp, 0, (Get-DividerMousePoint $Divider $cancelPosition))
        $afterFind = [EasyMarkdownToolbarGeometry]::Bounds($Divider)
        Assert-That ($afterFind.Top -gt $committed.Top -and $afterFind.Left -eq $committed.Left) 'Opening Find did not move the outline down while retaining its width.'
        Click-Control $App $SearchWindow 211 'the Find bar Close button'
        [void] (Wait-For $App 'the closed Find bar' { -not (Get-VisibleControl $SearchWindow $searchField) })
    }
}

function Test-DividerDragging([string] $Path, [Text.UTF8Encoding] $Codec) {
    Initialize-WindowGeometry
    $source = "# Outline`r`n`r`n| Path | Description |`r`n| --- | --- |`r`n" +
        ("| A content path | Text that wraps as the reading pane gets narrower. |`r`n" * 30)
    [IO.File]::WriteAllText($Path, $source, $Codec)
    $app = Start-TestApp $Path
    # Window coordinates must use the same physical pixels as the mouse messages.
    $dpiContext = [EasyMarkdownToolbarGeometry]::SetThreadDpiAwarenessContext([IntPtr](-4)) # Per-Monitor V2
    try {
        Assert-That ($dpiContext -ne [IntPtr]::Zero) 'The divider test could not use physical window coordinates.'
        $window = Wait-ForWindow $app $mainClass ''
        $reader = Wait-ForReader $app $window
        if (-not (Get-VisibleControl $window $outlineControl)) {
            [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $showOutline, [IntPtr]::Zero)
        }
        $outline = Wait-For $app 'the heading outline' { Get-VisibleControl $window $outlineControl }
        $outlineDivider = Wait-For $app 'the outline divider' { Get-VisibleControl $window 214 }
        Test-DividerGesture $app $outlineDivider $outline $reader 'outline' -SearchWindow $window

        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $split, [IntPtr]::Zero)
        $editor = Wait-For $app 'the split editor' { Get-VisibleControl $window $sourceControl }
        $reader = Wait-ForReader $app $window
        $divider = Wait-For $app 'the split divider' { Get-VisibleControl $window $splitDivider }
        Test-DividerGesture $app $divider $editor $reader 'split'
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $app
        Write-Output 'Passed outline and split dividers, drag guides, deferred resize, final release position, canceled drag, and opening Find during a drag.'
    }
    finally {
        if ($dpiContext -ne [IntPtr]::Zero) {
            [void] [EasyMarkdownToolbarGeometry]::SetThreadDpiAwarenessContext($dpiContext)
        }
        Dispose-TestApp $app
    }
}

function Test-WorkspaceToolbar([string] $Path, [Text.UTF8Encoding] $Codec) {
    Initialize-WindowGeometry

    $outlineButton = 229
    $searchButton = 230
    $editButton = 231
    $splitButton = 232
    $syncButton = 233
    $saveButton = 234
    $doneButton = 235
    $dirtyStatus = 236
    $readingMode = 241
    $sourceMode = 242
    $sourceEditMode = 243
    $outlineLabel = 244
    $buttonGetCheck = 0x00F0
    $keyDown = 0x0100
    $escape = 0x1B
    $source = "# Workspace`r`n`r`nDocument actions.`r`n"
    $neighbor = Join-Path ([IO.Path]::GetDirectoryName($Path)) 'workspace-tab-neighbor.md'
    [IO.File]::WriteAllText($Path, $source, $Codec)
    [IO.File]::WriteAllText($neighbor, '# A second document', $Codec)
    $app = Start-TestDocuments @($neighbor, $Path)
    try {
        $caption = [IO.Path]::GetFileName($Path) + ' ' + [char]0x2014 + ' EasyMarkdown'
        $window = Wait-ForWindow $app $mainClass $caption
        $reader = Wait-ForReader $app $window
        $edit = Wait-For $app 'the workspace Edit button' { Get-VisibleControl $window $editButton }
        Assert-That ([EasyMarkdownNativeChecks]::ClassName($edit) -eq 'Button') 'Workspace Edit is not a native button.'
        Assert-That (-not (Get-VisibleControl $window $doneButton)) 'Reading shows edit-only actions.'
        $outline = Wait-For $app 'the workspace Outline button' { Get-VisibleControl $window $outlineButton }
        $findControl = Get-VisibleControl $window $searchButton
        $outlineBox = [EasyMarkdownToolbarGeometry]::Bounds($outline)
        $editBox = [EasyMarkdownToolbarGeometry]::Bounds($edit)
        $findBox = [EasyMarkdownToolbarGeometry]::Bounds($findControl)
        $frame = [EasyMarkdownToolbarGeometry]::Bounds($window)
        Assert-That ($findBox.Left -gt ($frame.Left + $frame.Right) / 2 -and $editBox.Left -ge $findBox.Right -and
            $outlineBox.Top -eq $editBox.Top) 'Find and Edit must form a group on the right of the workspace toolbar.'
        $read = Get-VisibleControl $window $readingMode
        $sourceView = Get-VisibleControl $window $sourceMode
        Assert-That ($read -and $sourceView) 'Reading and Source must appear as a view selector.'
        $readBox = [EasyMarkdownToolbarGeometry]::Bounds($read)
        $sourceBox = [EasyMarkdownToolbarGeometry]::Bounds($sourceView)
        Assert-That ($outlineBox.Right -lt $readBox.Left -and $readBox.Right -eq $sourceBox.Left -and
            $sourceBox.Right -lt $findBox.Left) 'The two view segments must stay adjacent between the toolbar groups.'
        $tabBand = Wait-For $app 'the document tab strip' { Get-VisibleControl $window 220 }
        Assert-That ([EasyMarkdownToolbarGeometry]::Bounds($tabBand).Top -ge $editBox.Bottom) 'The tab strip covers the toolbar.'
        Assert-That ([EasyMarkdownNativeChecks]::Send($read, $buttonGetCheck, 0, 0) -eq 1) 'Reading is not selected.'
        Click-Control $app $window $sourceMode 'select read-only source'
        [void] (Wait-For $app 'read-only source and its selected segment' {
            $view = Get-VisibleControl $window $sourceControl
            $view -and [EasyMarkdownNativeChecks]::Send($view, $sciGetReadOnly, 0, 0) -eq 1 -and
                [EasyMarkdownNativeChecks]::Send($sourceView, $buttonGetCheck, 0, 0) -eq 1 -and
                [EasyMarkdownNativeChecks]::Send($read, $buttonGetCheck, 0, 0) -eq 0
        })
        Click-Control $app $window $readingMode 'return to rendered reading'
        $reader = Wait-ForReader $app $window
        $documentMenu = [EasyMarkdownNativeChecks]::GetSubMenu([EasyMarkdownNativeChecks]::GetMenu($window), 2)
        [void] [EasyMarkdownNativeChecks]::Send($window, $wmCommand, $reading, 0)
        Click-Control $app $window $sourceMode 'show source after lightweight reading'
        [void] (Wait-For $app 'read-only source after lightweight reading' { Get-VisibleControl $window $sourceControl })
        Click-Control $app $window $readingMode 'restore the previous reading mode'
        $reader = Wait-For $app 'the previous Markdown presentation' {
            if ([EasyMarkdownNativeChecks]::GetMenuState($documentMenu, $reading, 0) -band 8) {
                Get-VisibleControl $window $readerControl
            }
        }
        $wasOutlineShown = $null -ne (Get-VisibleControl $window 206)
        Click-Control $app $window $outlineButton 'the workspace Outline button'
        [void] (Wait-For $app 'the toggled outline' { ($null -ne (Get-VisibleControl $window 206)) -ne $wasOutlineShown })
        Assert-That (([EasyMarkdownNativeChecks]::Send($outline, $buttonGetCheck, 0, 0) -eq 1) -ne $wasOutlineShown) 'The outline button does not expose its active state.'

        [void] [EasyMarkdownNativeChecks]::Send($window, 0x0007, 0, 0)
        [EasyMarkdownNativeChecks]::Post($reader, 0x0100, 9, [IntPtr]::Zero)
        [void] (Wait-For $app 'keyboard focus on the native Outline button' { [EasyMarkdownToolbarGeometry]::Focus($window) -eq $outline })
        [EasyMarkdownNativeChecks]::Post($outline, 0x0100, 0x0D, [IntPtr]::Zero)
        [void] (Wait-For $app 'the outline and its title restored by Enter' {
            (($null -ne (Get-VisibleControl $window $outlineControl)) -eq $wasOutlineShown) -and
                (($null -ne (Get-VisibleControl $window $outlineLabel)) -eq $wasOutlineShown)
        })

        Click-Control $app $window $searchButton 'the workspace Find button'
        [void] (Wait-For $app 'workspace find field' { Get-VisibleControl $window $searchField })
        Click-Control $app $window $searchButton 'close search using the workspace Find button'
        [void] (Wait-For $app 'the closed workspace find bar' { -not (Get-VisibleControl $window $searchField) })

        Click-Control $app $window $editButton 'the workspace Edit button'
        $editor = Wait-For $app 'editable source from the workspace toolbar' { Get-VisibleControl $window $sourceControl }
        $saveControl = Wait-For $app 'workspace Save button' { Get-VisibleControl $window $saveButton }
        Assert-That (-not [EasyMarkdownToolbarGeometry]::IsWindowEnabled($saveControl)) 'A clean workspace enables Save.'
        $editSourceView = Get-VisibleControl $window $sourceEditMode
        Assert-That ($editSourceView -and [EasyMarkdownNativeChecks]::Send($editSourceView, $buttonGetCheck, 0, 0) -eq 1) 'Editing does not select its Source segment.'
        [EasyMarkdownNativeChecks]::Post($editor, 0x0100, 0x75, [IntPtr]::Zero)
        [void] (Wait-For $app 'F6 moving from the editor back to the workspace toolbar' {
            [EasyMarkdownToolbarGeometry]::Focus($window) -eq $outline
        })
        Click-Control $app $window $splitButton 'the workspace Split button'
        $reader = Wait-ForReader $app $window
        $sync = Wait-For $app 'workspace scroll synchronization' { Get-VisibleControl $window $syncButton }
        Assert-That ([EasyMarkdownNativeChecks]::Send($sync, $buttonGetCheck, 0, 0) -eq 1) 'Split does not initially synchronize scrolling.'
        Click-Control $app $window $syncButton 'toggle workspace scroll synchronization'
        [void] (Wait-For $app 'unsynchronized scroll button' { [EasyMarkdownNativeChecks]::Send($sync, $buttonGetCheck, 0, 0) -eq 0 })
        Click-Control $app $window $splitButton 'select the active Split segment again'
        Assert-That ([EasyMarkdownNativeChecks]::IsWindowVisible($reader)) 'Selecting Split again left the split view.'
        Test-SplitReaderStatistics $app $window $reader
        Test-SettingsWithDocumentOpen $app $window $editor $reader $source

        $context = [EasyMarkdownToolbarGeometry]::SetThreadDpiAwarenessContext([IntPtr](-4))
        Assert-That ($context -ne [IntPtr]::Zero) 'The narrow workspace test could not use physical coordinates.'
        [EasyMarkdownToolbarGeometry]::Narrow($window)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $sciGoToPosition, $Codec.GetByteCount($source), 0)
        [void] [EasyMarkdownNativeChecks]::Send($editor, $wmChar, 0x21, 1)
        [void] (Wait-For $app 'visible unsaved workspace status' { Get-VisibleControl $window $dirtyStatus })
        $frame = [EasyMarkdownToolbarGeometry]::Bounds($window)
        $pane = [EasyMarkdownToolbarGeometry]::Bounds($editor)
        Assert-That ($pane.Right -gt $pane.Left -and $pane.Bottom -gt $pane.Top) 'The narrow toolbar leaves no space for the document.'
        $boxes = @()
        foreach ($id in @($outlineButton, $dirtyStatus, $sourceEditMode, $splitButton, $syncButton, $searchButton, $saveButton, $doneButton)) {
            $button = Wait-For $app "workspace toolbar control $id at narrow width" { Get-VisibleControl $window $id }
            $box = [EasyMarkdownToolbarGeometry]::Bounds($button)
            Assert-That ($box.Left -gt $frame.Left -and $box.Right -lt $frame.Right -and $box.Right -gt $box.Left -and
                $box.Bottom -gt $box.Top -and $box.Bottom -le $pane.Top) "Workspace control $id is clipped or covers the document."
            foreach ($previousBox in $boxes) {
                Assert-That ($previousBox.Right -le $box.Left -or $box.Right -le $previousBox.Left -or
                    $previousBox.Bottom -le $box.Top -or $box.Bottom -le $previousBox.Top) "Workspace control $id overlaps another command."
            }
            $boxes += $box
        }
        $preview = [EasyMarkdownToolbarGeometry]::Bounds($reader)
        $minimumPane = (179 * [EasyMarkdownToolbarGeometry]::GetDpiForWindow($window)) / 96
        Assert-That (($pane.Right - $pane.Left) -ge $minimumPane -and ($preview.Right - $preview.Left) -ge $minimumPane) `
            "The sidebar squeezes the two document panes ($($pane.Right - $pane.Left), $($preview.Right - $preview.Left)) below $minimumPane pixels."
        Click-Control $app $window $searchButton 'open Find at narrow width'
        $field = Wait-For $app 'the focused narrow Find field' {
            $control = Get-VisibleControl $window $searchField
            if ($control -and [EasyMarkdownToolbarGeometry]::Focus($window) -eq $control) { $control }
        }
        $fieldBox = [EasyMarkdownToolbarGeometry]::Bounds($field)
        Assert-That ($fieldBox.Right - $fieldBox.Left -ge $minimumPane / 2) 'The narrow Find field is clipped.'
        [EasyMarkdownNativeChecks]::Post($field, $keyDown, $escape, [IntPtr]1)
        [void] (Wait-For $app 'Esc to close the narrow Find field' { -not (Get-VisibleControl $window $searchField) })
        Click-Control $app $window $saveButton 'save from the workspace toolbar'
        [void] (Wait-For $app 'clean state after toolbar Save' { -not (Get-VisibleControl $window $dirtyStatus) })
        Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($source + '!'))

        [void] [EasyMarkdownNativeChecks]::Send($editor, $wmChar, 0x3F, 1)
        Click-Control $app $window $doneButton 'save and finish from the workspace toolbar'
        [void] (Wait-For $app 'the reader after saving and finishing' {
            (Get-VisibleControl $window $readerControl) -and -not (Get-VisibleControl $window $sourceControl)
        })
        Assert-FileBytes $Path ($Codec.GetPreamble() + $Codec.GetBytes($source + '!?'))
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, 1024, [IntPtr]::Zero) # Exit all documents.
        Assert-CleanExit $app
        Write-Output 'Passed native workspace toolbar, keyboard access, open-document settings, selection statistics, narrow layout, and saving.'
    }
    finally {
        if (Test-Path variable:context) { [void] [EasyMarkdownToolbarGeometry]::SetThreadDpiAwarenessContext($context) }
        Dispose-TestApp $app
    }
}

$tempRoot = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$fixtureName = 'EasyMarkdown-native-' + [Guid]::NewGuid().ToString('N')
$fixture = Join-Path $tempRoot $fixtureName
[void] (New-Item -ItemType Directory -Path $fixture)
try {
    $unicode = (-join [char[]](0x4E2D, 0x6587)) + ' ' + [char]::ConvertFromUtf32(0x1F680)
    $path = Join-Path $fixture "startup $unicode.txt"
    $source = "# $unicode`r`n`r`nBody"
    $codec = [Text.UTF8Encoding]::new($true, $true)
    if ($WorkspaceToolbarOnly) {
        Test-WorkspaceToolbar (Join-Path $fixture 'workspace-toolbar.md') $codec
        return
    }
    if ($CompositionOnly) {
        Test-Replace (Join-Path $fixture 'replace.md') $unicode $codec
        Test-SplitWorkspace (Join-Path $fixture 'split.md') $codec
        return
    }
    if ($DividerDragOnly) {
        Test-DividerDragging (Join-Path $fixture 'dividers.md') $codec
        return
    }
    if ($AppearanceOnly) {
        Test-WindowAppearance (Join-Path $fixture 'appearance.md') $codec
        return
    }
    if ($SourceOutlineOnly) {
        Test-SourceOutline (Join-Path $fixture 'source-outline.md') $unicode $codec
        return
    }
    if ($FontsOnly) {
        Test-DocumentFontSettings (Join-Path $fixture 'document-fonts.md') $codec
        return
    }
    Test-EditMenu (Join-Path $fixture 'edit-menu.md') $codec
    if ($EditMenuOnly) { return }
    [IO.File]::WriteAllText($path, $source, $codec)
    Test-EmptyWindow $path $source
    Test-DocumentWindow $path $source $codec
    Test-DeferredExternalReload (Join-Path $fixture 'automatic-reload.txt') (Join-Path $fixture 'neighbor.txt') $codec
    Test-ReadingWorkspace (Join-Path $fixture 'reading.md') $unicode $codec
    Test-SourceOutline (Join-Path $fixture 'source-outline.md') $unicode $codec
    Test-DividerDragging (Join-Path $fixture 'dividers.md') $codec
    Test-OversizeReadingFallback (Join-Path $fixture 'oversized.md') $codec
    Test-MaximumUtf16Document (Join-Path $fixture 'largest.md')
    Test-SplitWorkspace (Join-Path $fixture 'split.md') $codec
    Test-ConfigurationFormatting (Join-Path $fixture 'format.json') $unicode $codec
    Test-Replace (Join-Path $fixture 'replace.md') $unicode $codec
    Test-WorkspaceToolbar (Join-Path $fixture 'workspace-toolbar.md') $codec
    Test-DocumentFontSettings (Join-Path $fixture 'document-fonts.md') $codec
    Test-WindowAppearance (Join-Path $fixture 'appearance.md') $codec
}
finally {
    $directory = Get-Item -LiteralPath $fixture -Force
    $separator = [IO.Path]::DirectorySeparatorChar
    if ($directory.Parent.FullName.TrimEnd($separator) -ne $tempRoot.TrimEnd($separator) -or
        $directory.Name -ne $fixtureName -or
        ($directory.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Unexpected test fixture path '$($directory.FullName)'."
    }
    Remove-Item -LiteralPath $directory.FullName -Recurse -Force
}
