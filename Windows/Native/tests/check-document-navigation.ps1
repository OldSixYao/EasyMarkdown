param([Parameter(Mandatory)] [string] $Executable, [switch] $FilePickerOnly)

. (Join-Path $PSScriptRoot 'native-window-harness.ps1') -Executable $Executable

$root = [IO.Path]::GetFullPath($env:EASYMARKDOWN_TEST_DATA)
$directory = Join-Path $root ('relative ' + [char]0x56FE)
[void][IO.Directory]::CreateDirectory($directory)
$basePath = Join-Path $root 'origin.md'
$targetPath = Join-Path $directory 'target.md'
$targetName = [Uri]::EscapeDataString([IO.Path]::GetFileName($directory)) + '/target.md#final-section'
$codec = [Text.UTF8Encoding]::new($false, $true)
[IO.File]::WriteAllText($basePath, "[Open relative document]($targetName)`r`n", $codec)
[IO.File]::WriteAllText($targetPath, ("# Initial`r`n`r`n" + ("A body line.`r`n`r`n" * 140) + "## Final section`r`n`r`nFinish."), $codec)

function Test-MultiFilePicker {
    $first = Join-Path $root 'one.md'
    $second = Join-Path $root 'two.md'
    [IO.File]::WriteAllText($first, '# One', $codec)
    [IO.File]::WriteAllText($second, '# Two', $codec)
    $pickerApp = Start-TestApp
    try {
        $welcome = Wait-ForWindow $pickerApp $mainClass 'EasyMarkdown'
        Click-Control $pickerApp $welcome $openButton 'the open button for multi-selection'
        $picker = Wait-ForWindow $pickerApp $dialogClass $openCaption
        $names = '"' + $first + '" "' + $second + '"'
        Choose-FileInDialog $pickerApp $picker $names
        $oneTitle = 'one.md ' + [char]0x2014 + ' EasyMarkdown'
        $twoTitle = 'two.md ' + [char]0x2014 + ' EasyMarkdown'
        $other = Wait-For $pickerApp 'the second document opened by the same picker' {
            $initial = [EasyMarkdownNativeChecks]::Caption($welcome)
            if ($initial -in @($oneTitle, $twoTitle)) {
                $otherTitle = if ($initial -eq $oneTitle) { $twoTitle } else { $oneTitle }
                $next = [EasyMarkdownNativeChecks]::FindWindow($pickerApp.Id, $mainClass, $otherTitle)
                if ($next -ne [IntPtr]::Zero -and $next -ne $welcome) { $next }
            }
        }
        [EasyMarkdownNativeChecks]::Post($other, $wmCommand, 1024, [IntPtr]::Zero)
        Assert-CleanExit $pickerApp
        Write-Output 'Passed opening multiple documents with one native file picker.'
    }
    finally { Dispose-TestApp $pickerApp }
}

function Test-DisclosureSearch {
    $path = Join-Path $root 'folding.md'
    $source = '<details><summary>Extra information</summary><p>Disclosure search needle</p></details>'
    [IO.File]::WriteAllText($path, $source, $codec)
    $foldingApp = Start-TestApp $path
    try {
        $window = Wait-ForWindow $foldingApp $mainClass ('folding.md ' + [char]0x2014 + ' EasyMarkdown')
        $view = Wait-For $foldingApp 'the disclosure reader' { Get-VisibleControl $window $readerControl }
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $showSearch, [IntPtr]::Zero)
        $field = Wait-For $foldingApp 'the search field' { Get-VisibleControl $window $searchField }
        $count = Wait-For $foldingApp 'the search count' { Get-VisibleControl $window $searchCount }
        [EasyMarkdownNativeChecks]::SetText($field, 'Disclosure search needle')
        [void] (Wait-For $foldingApp 'the hidden body excluded from search' { [EasyMarkdownNativeChecks]::Caption($count) -match '^0' })
        [void] [EasyMarkdownNativeChecks]::Send($view, 0x0100, 0x0D, 1)
        [void] (Wait-For $foldingApp 'the expanded body included in search' { [EasyMarkdownNativeChecks]::Caption($count) -match '^1' })
        [void] [EasyMarkdownNativeChecks]::Send($view, 0x0100, 0x20, 1)
        [void] (Wait-For $foldingApp 'the collapsed body removed from search' { [EasyMarkdownNativeChecks]::Caption($count) -match '^0' })
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $foldingApp
        Assert-FileBytes $path ($codec.GetBytes($source))
        Write-Output 'Passed live search updates as disclosure visibility changes.'
    }
    finally { Dispose-TestApp $foldingApp }
}

function Test-HtmlFragmentAndTableSearch {
    $path = Join-Path $root 'html-structure.md'
    $padding = ('A paragraph before the named destination.' + "`r`n`r`n") * 110
    $source = ("[Jump to the fragment](#named-destination)`r`n`r`n" + ($padding -join '') +
        '<table><tr><td><details><summary>More</summary>' + "`r`n`r`n" +
        '<table><tr><th>First</th><th>Second</th></tr><tr><td>Cell needle<span id="named-destination"></span></td>' +
        '<td>Separate entry</td></tr></table>' + "`r`n`r`n" + '</details></td><td>Outer side</td></tr></table>')
    [IO.File]::WriteAllText($path, $source, $codec)
    $htmlApp = Start-TestApp $path
    try {
        $window = Wait-ForWindow $htmlApp $mainClass ('html-structure.md ' + [char]0x2014 + ' EasyMarkdown')
        $view = Wait-For $htmlApp 'the HTML reader' { Get-VisibleControl $window $readerControl }
        [EasyMarkdownNativeChecks]::Post($view, 0x0100, 0x0D, [IntPtr]1)
        [void] (Wait-For $htmlApp 'the named HTML fragment inside a disclosure' {
            [EasyMarkdownNativeChecks]::GetScrollPos($view, $verticalScrollBar) -gt 1000
        })
        [EasyMarkdownNativeChecks]::Post($window, $wmCommand, $showSearch, [IntPtr]::Zero)
        $field = Wait-For $htmlApp 'the HTML search field' { Get-VisibleControl $window $searchField }
        $count = Wait-For $htmlApp 'the HTML search count' { Get-VisibleControl $window $searchCount }
        [EasyMarkdownNativeChecks]::SetText($field, 'Cell needle')
        [void] (Wait-For $htmlApp 'the opened table cell in search' { [EasyMarkdownNativeChecks]::Caption($count) -match '^1' })
        [EasyMarkdownNativeChecks]::SetText($field, 'needle' + "`t" + 'Separate')
        [void] (Wait-For $htmlApp 'the search stays within a table cell' { [EasyMarkdownNativeChecks]::Caption($count) -match '^0' })
        [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
        Assert-CleanExit $htmlApp
        Assert-FileBytes $path ($codec.GetBytes($source))
        Write-Output 'Passed named HTML fragment navigation, in-cell disclosure expansion across blank lines and nested table cell search.'
    }
    finally { Dispose-TestApp $htmlApp }
}

if ($FilePickerOnly) {
    Test-MultiFilePicker
    return
}

$app = Start-TestApp $basePath
try {
    $originTitle = 'origin.md ' + [char]0x2014 + ' EasyMarkdown'
    $targetTitle = 'target.md ' + [char]0x2014 + ' EasyMarkdown'
    $origin = Wait-ForWindow $app $mainClass $originTitle
    $reader = Wait-For $app 'the original document' { Get-VisibleControl $origin $readerControl }
    [EasyMarkdownNativeChecks]::Post($reader, 0x0100, 0x0D, [IntPtr]1) # WM_KEYDOWN, Enter on the first link
    $target = Wait-ForWindow $app $mainClass $targetTitle
    $targetReader = Wait-For $app 'the linked document' { Get-VisibleControl $target $readerControl }
    [void] (Wait-For $app 'the requested offscreen heading' {
        [EasyMarkdownNativeChecks]::GetScrollPos($targetReader, $verticalScrollBar) -gt 1200
    })
    [EasyMarkdownNativeChecks]::Post($target, $wmCommand, 1037, [IntPtr]::Zero)
    $welcome = Wait-ForWindow $app $mainClass 'EasyMarkdown'
    Assert-That ($welcome -ne $target -and $welcome -ne $origin) 'The welcome command replaced an open document.'
    Click-Control $app $welcome 237 'the most recently opened document on the welcome window'
    $reactivated = Wait-ForWindow $app $mainClass $targetTitle
    Assert-That ($reactivated -eq $target) 'The welcome window opened a duplicate document.'
    Assert-That ([EasyMarkdownNativeChecks]::IsWindow($origin)) 'Opening the relative link closed its source document.'
    [EasyMarkdownNativeChecks]::Post($reactivated, $wmCommand, 1029, [IntPtr]::Zero)
    $aboutTitle = (-join [char[]](0x5173, 0x4E8E)) + ' EasyMarkdown'
    $about = Wait-ForWindow $app $dialogClass $aboutTitle
    [EasyMarkdownNativeChecks]::Post($about, $wmClose, 0, [IntPtr]::Zero)
    [void] (Wait-For $app 'the About dialog to close' { -not [EasyMarkdownNativeChecks]::IsWindow($about) })

    $newTab = 1038
    $fileMenu = [EasyMarkdownNativeChecks]::GetSubMenu([EasyMarkdownNativeChecks]::GetMenu($reactivated), 0)
    $state = [EasyMarkdownNativeChecks]::GetMenuState($fileMenu, $newTab, 0)
    Assert-That (($state -band 3) -eq 0) 'The File menu does not offer New Tab while tabs are enabled.'
    $third = Join-Path $root 'third.md'
    [IO.File]::WriteAllText($third, '# Third', $codec)
    [EasyMarkdownNativeChecks]::Post($reactivated, $wmCommand, $newTab, [IntPtr]::Zero)
    $tabPicker = Wait-ForWindow $app $dialogClass $openCaption
    Choose-FileInDialog $app $tabPicker $third
    $thirdWindow = Wait-ForWindow $app $mainClass ('third.md ' + [char]0x2014 + ' EasyMarkdown')
    [void] (Wait-For $app 'the selected new document tab' {
        (Get-VisibleControl $thirdWindow $readerControl) -and -not [EasyMarkdownNativeChecks]::IsWindowVisible($reactivated)
    })
    Assert-That ([EasyMarkdownNativeChecks]::IsWindow($reactivated)) 'Opening a new tab closed the previous document.'

    [EasyMarkdownNativeChecks]::Post($thirdWindow, $wmCommand, 1019, [IntPtr]::Zero)
    $settings = Wait-ForWindow $app $dialogClass (-join [char[]](0x8BBE, 0x7F6E))
    $tabs = Get-VisibleControl $settings 4407
    Assert-That ($null -ne $tabs) 'The document tabs setting is missing.'
    [void] [EasyMarkdownNativeChecks]::Send($tabs, 0x00F1, 0, 0) # BM_SETCHECK, BST_UNCHECKED
    Click-Control $app $settings $acceptDialog 'disable document tabs'
    $thirdMenu = [EasyMarkdownNativeChecks]::GetSubMenu([EasyMarkdownNativeChecks]::GetMenu($thirdWindow), 0)
    [void] (Wait-For $app 'the disabled New Tab command and reopened independent document' {
        ([EasyMarkdownNativeChecks]::GetMenuState($thirdMenu, $newTab, 0) -band 3) -ne 0 -and
            [EasyMarkdownNativeChecks]::IsWindowVisible($reactivated)
    })
    [EasyMarkdownNativeChecks]::Post($thirdWindow, $wmCommand, 1024, [IntPtr]::Zero)
    Assert-CleanExit $app
    Write-Output 'Passed local Markdown links, welcome, recent documents and opening a new tab from the File menu.'
}
finally { Dispose-TestApp $app }

Test-MultiFilePicker
Test-DisclosureSearch
Test-HtmlFragmentAndTableSearch
