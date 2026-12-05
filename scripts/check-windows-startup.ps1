[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Executable
)

$ErrorActionPreference = 'Stop'
if ($env:OS -ne 'Windows_NT') { throw 'This check requires a Windows desktop session.' }
$appPath = (Resolve-Path -LiteralPath $Executable).ProviderPath
Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes

function Wait-ForControl($App, [string] $AutomationId) {
    $condition = [System.Windows.Automation.PropertyCondition]::new(
        [System.Windows.Automation.AutomationElement]::AutomationIdProperty, $AutomationId)
    $timeout = [System.Diagnostics.Stopwatch]::StartNew()
    while ($timeout.Elapsed.TotalSeconds -lt 15) {
        $App.Refresh()
        if ($App.HasExited) { throw "EasyMarkdown exited with code $($App.ExitCode)." }
        if ($App.MainWindowHandle -ne [IntPtr]::Zero) {
            $window = [System.Windows.Automation.AutomationElement]::FromHandle($App.MainWindowHandle)
            $control = $window.FindFirst([System.Windows.Automation.TreeScope]::Descendants, $condition)
            if ($null -ne $control -and -not $control.Current.IsOffscreen) { return $control }
        }
        Start-Sleep -Milliseconds 150
    }
    throw "The expected control was not shown: $AutomationId."
}

function Test-Startup([string] $Scenario, [string] $Control, [string] $Document) {
    $launch = @{ FilePath = $appPath; PassThru = $true }
    if ($Document) { $launch.ArgumentList = '"' + $Document + '"' }
    $app = Start-Process @launch
    try {
        $visibleControl = Wait-ForControl $app $Control
        if ($Control -eq 'NativeReader') {
            $textPattern = $visibleControl.GetCurrentPattern([System.Windows.Automation.TextPattern]::Pattern)
            $content = $textPattern.DocumentRange.GetText(-1)
            if (-not $content.StartsWith('Startup sample') -or -not $content.Contains('Searchable body.')) {
                throw 'The startup document was not rendered in the native reader.'
            }
        }
        & (Join-Path $PSScriptRoot 'measure-windows-memory.ps1') -ProcessId $app.Id -ExpectNoWebView2 |
            Select-Object @{Name = 'Scenario'; Expression = { $Scenario }}, *
    }
    finally {
        $app.Refresh()
        if (-not $app.HasExited) {
            [void] $app.CloseMainWindow()
            if (-not $app.WaitForExit(4000)) {
                $app.Kill()
                $app.WaitForExit()
            }
        }
        $app.Dispose()
    }
}

$temporaryDirectory = Join-Path ([System.IO.Path]::GetTempPath()) ('EasyMarkdown-startup-' + [Guid]::NewGuid())
[void] [System.IO.Directory]::CreateDirectory($temporaryDirectory)
try {
    $documentPath = Join-Path $temporaryDirectory 'startup sample.md'
    [System.IO.File]::WriteAllText($documentPath, "# Startup sample`r`n`r`n**Searchable** body.`r`n")
    Test-Startup -Scenario 'empty' -Control 'WelcomeOpenButton'
    Test-Startup -Scenario 'markdown' -Control 'NativeReader' -Document $documentPath
}
finally {
    [System.IO.Directory]::Delete($temporaryDirectory, $true)
}
