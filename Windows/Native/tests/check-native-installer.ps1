[CmdletBinding(DefaultParameterSetName = 'Install')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Install')] [string] $Installer,
    [Parameter(Mandatory, ParameterSetName = 'Install')] [string] $Archive,
    [Parameter(ParameterSetName = 'Install')] [string] $DesktopLauncher,
    [Parameter(Mandatory, ParameterSetName = 'Startup')] [string] $InstalledExecutable
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if ($env:OS -ne 'Windows_NT') { throw '安装验证需要 Windows。' }

function Test-InstalledStartup([string] $Executable) {
    if (-not $env:EASYMARKDOWN_TEST_DESKTOP -or -not $env:EASYMARKDOWN_TEST_DATA) {
        throw '请通过独立桌面启动器运行应用启动检查。'
    }
    $startup = [System.Diagnostics.ProcessStartInfo]::new($Executable)
    $startup.UseShellExecute = $false
    $app = [System.Diagnostics.Process]::Start($startup)
    try {
        $timer = [System.Diagnostics.Stopwatch]::StartNew()
        while ($timer.Elapsed.TotalSeconds -lt 15) {
            $app.Refresh()
            if ($app.HasExited) { throw "应用启动后退出，退出码为 $($app.ExitCode)。" }
            if ($app.MainWindowHandle -ne [IntPtr]::Zero -and $app.MainWindowTitle -eq 'EasyMarkdown') {
                return
            }
            Start-Sleep -Milliseconds 150
        }
        throw '应用未显示起始窗口。'
    }
    finally {
        if (-not $app.HasExited) {
            [void] $app.CloseMainWindow()
            if (-not $app.WaitForExit(4000)) {
                $app.Kill()
                [void] $app.WaitForExit(4000)
            }
        }
        $app.Dispose()
    }
}

if ($PSCmdlet.ParameterSetName -eq 'Startup') {
    Test-InstalledStartup (Resolve-Path -LiteralPath $InstalledExecutable).ProviderPath
    return
}

$uninstallSubkey = 'Software\Microsoft\Windows\CurrentVersion\Uninstall\{BC5BEA6D-A7B1-4E78-A502-623549D0B0F6}_is1'

function Get-UninstallRecord([Microsoft.Win32.RegistryHive] $Hive, [Microsoft.Win32.RegistryView] $View) {
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey($Hive, $View)
    try {
        $key = $base.OpenSubKey($uninstallSubkey)
        if ($null -eq $key) { return }
        try {
            [PSCustomObject]@{
                InstallLocation = [string] $key.GetValue('InstallLocation')
                DisplayVersion = [string] $key.GetValue('DisplayVersion')
                UninstallString = [string] $key.GetValue('UninstallString')
            }
        }
        finally { $key.Dispose() }
    }
    finally { $base.Dispose() }
}

function Test-InstalledFiles([string] $Bin, [string] $ZipPath) {
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $files = [System.Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    foreach ($item in Get-ChildItem -LiteralPath $Bin -Force) {
        if ($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "程序目录中存在附加目录或链接：$($item.Name)"
        }
        [void] $files.Add($item.Name)
    }
    $zip = [IO.Compression.ZipFile]::OpenRead($ZipPath)
    try {
        foreach ($entry in $zip.Entries) {
            if (-not $files.Remove($entry.FullName)) {
                throw "安装目录缺少更新压缩包中的文件：$($entry.FullName)"
            }
            $content = $entry.Open()
            try { $expected = (Get-FileHash -InputStream $content -Algorithm SHA256).Hash }
            finally { $content.Dispose() }
            $actual = (Get-FileHash -LiteralPath (Join-Path $Bin $entry.FullName) -Algorithm SHA256).Hash
            if ($actual -ne $expected) { throw "安装文件与更新压缩包的内容不一致：$($entry.FullName)" }
        }
        if ($files.Count -ne 0) { throw "程序目录中存在更新压缩包未包含的文件：$($files -join '、')" }
    }
    finally { $zip.Dispose() }
}

function Invoke-SilentProcess([string] $Executable, [string[]] $Arguments, [string] $Log) {
    $process = Start-Process -FilePath $Executable -ArgumentList ($Arguments + ('/LOG="' + $Log + '"')) `
        -WindowStyle Hidden -PassThru -Wait
    try { return $process.ExitCode }
    finally { $process.Dispose() }
}

function Test-UnrecognizedProgramDirectory([string] $Root, [string] $Log) {
    $foreignBin = Join-Path $Root 'bin'
    $foreignLicense = Join-Path $foreignBin 'Scintilla-LICENSE.txt'
    $foreignUninstaller = Join-Path $Root 'unins000.exe'
    $licenseContents = '另一个程序的许可文件。'
    [void] (New-Item -ItemType Directory -Path $foreignBin)
    [IO.File]::WriteAllText($foreignLicense, $licenseContents)
    try {
        $code = Invoke-SilentProcess $setup ($setupArguments + ('/DIR="' + $Root + '"')) $Log
        $reason = 'PrepareToInstall failed: Select a folder with an empty or existing EasyMarkdown program directory.'
        if ($code -ne 7 -or -not [IO.File]::ReadAllText($Log).Contains($reason)) {
            throw "安装程序未按预期拒绝仅含同名许可文件的程序目录，退出码为 $code。"
        }
        if (@(Get-ChildItem -LiteralPath $foreignBin -Force).Count -ne 1 -or
            [IO.File]::ReadAllText($foreignLicense) -cne $licenseContents -or
            (Get-UninstallRecord CurrentUser Registry64) -or (Test-Path -LiteralPath $userLink)) {
            throw '安装程序改动了已有程序目录或添加了安装登记。'
        }
    }
    finally {
        if (Test-Path -LiteralPath $foreignUninstaller -PathType Leaf) {
            $code = Invoke-SilentProcess $foreignUninstaller $silent (Join-Path $temporaryDirectory 'foreign-cleanup.log')
            if ($code -ne 0) { throw "未能清理用于验证目录保护的测试安装，退出码为 $code。" }
        }
    }
    Remove-Item -LiteralPath $foreignLicense
    [IO.Directory]::Delete($foreignBin)
    [IO.Directory]::Delete($Root)
}

function Test-UpdateHandoffLock([string] $LockedSetupLog, [string] $LockedUninstallLog) {
    $registrationBefore = Get-UninstallRecord CurrentUser Registry64 | ConvertTo-Json -Compress
    $metadata = @(Get-ChildItem -LiteralPath $installRoot -Force -File | Get-FileHash -Algorithm SHA256)
    $shortcutHash = (Get-FileHash -LiteralPath $userLink -Algorithm SHA256).Hash
    $lockPath = Join-Path $installRoot '.bin.easymarkdown-handoff.lock'
    $lock = [IO.FileStream]::new($lockPath, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write,
        [IO.FileShare]::None, 4096, [IO.FileOptions]::DeleteOnClose)
    try {
        $code = Invoke-SilentProcess $setup $installArguments $LockedSetupLog
        $reason = 'PrepareToInstall failed: Wait for EasyMarkdown to finish updating, then try again.'
        if ($code -ne 7 -or -not [IO.File]::ReadAllText($LockedSetupLog).Contains($reason)) {
            throw "升级交接期间，安装程序未按预期拒绝重装，退出码为 $code。"
        }
        $code = Invoke-SilentProcess $uninstaller $silent $LockedUninstallLog
        if ($code -eq 0 -or -not [IO.File]::ReadAllText($LockedUninstallLog).Contains('InitializeUninstall returned False; aborting.')) {
            throw "升级交接期间，卸载器未按预期中止，退出码为 $code。"
        }
    }
    finally { $lock.Dispose() }

    Test-InstalledFiles $bin $releaseArchive
    foreach ($file in $metadata) {
        if ((Get-FileHash -LiteralPath $file.Path -Algorithm SHA256).Hash -ne $file.Hash) {
            throw "升级交接期间的操作改动了安装文件：$($file.Path)"
        }
    }
    if ((Get-UninstallRecord CurrentUser Registry64 | ConvertTo-Json -Compress) -cne $registrationBefore -or
        (Get-FileHash -LiteralPath $userLink -Algorithm SHA256).Hash -ne $shortcutHash) {
        throw '升级交接期间的操作改动了卸载登记或开始菜单快捷方式。'
    }
}

$setup = (Resolve-Path -LiteralPath $Installer).ProviderPath
$releaseArchive = (Resolve-Path -LiteralPath $Archive).ProviderPath
if ($DesktopLauncher) { $DesktopLauncher = (Resolve-Path -LiteralPath $DesktopLauncher).ProviderPath }

$userLink = Join-Path ([Environment]::GetFolderPath('Programs')) 'EasyMarkdown.lnk'
$commonLink = Join-Path ([Environment]::GetFolderPath('CommonPrograms')) 'EasyMarkdown.lnk'
foreach ($hive in 'CurrentUser', 'LocalMachine') {
    foreach ($view in 'Registry64', 'Registry32') {
        if (Get-UninstallRecord $hive $view) { throw '检测到已有 EasyMarkdown 卸载登记。' }
    }
}
if ((Test-Path -LiteralPath $userLink) -or (Test-Path -LiteralPath $commonLink)) {
    throw '检测到已有 EasyMarkdown 开始菜单快捷方式。'
}

$temporaryDirectory = Join-Path ([IO.Path]::GetTempPath()) ('EasyMarkdown 安装验证 ' + [Guid]::NewGuid())
[void] (New-Item -Path $temporaryDirectory -ItemType Directory)
$installRoot = Join-Path $temporaryDirectory 'EasyMarkdown'
$bin = Join-Path $installRoot 'bin'
$appPath = Join-Path $bin 'EasyMarkdown.exe'
$uninstaller = Join-Path $installRoot 'unins000.exe'
$updateBackup = Join-Path $installRoot ('.bin.easymarkdown-kept-' + [Guid]::NewGuid().ToString('B').ToUpperInvariant())
$mixedBackup = Join-Path $installRoot ('.bin.easymarkdown-kept-' + [Guid]::NewGuid().ToString('B').ToUpperInvariant())
$userFile = Join-Path $installRoot 'personal-notes.md'
$mixedNote = Join-Path $mixedBackup 'personal-notes.md'
$mixedProgram = Join-Path $mixedBackup 'EasyMarkdown.exe'
$noteContents = '安装验收保留文件。'
$setupLog = Join-Path $temporaryDirectory 'setup.log'
$uninstallLog = Join-Path $temporaryDirectory 'uninstall.log'
$conflictLog = Join-Path $temporaryDirectory 'conflicting-folder.log'
$lockedSetupLog = Join-Path $temporaryDirectory 'locked-setup.log'
$lockedUninstallLog = Join-Path $temporaryDirectory 'locked-uninstall.log'
$silent = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART')
$setupArguments = $silent + @('/SP-', '/LANG=english')
$installArguments = $setupArguments + ('/DIR="' + $installRoot + '"')

try {
    Test-UnrecognizedProgramDirectory (Join-Path $temporaryDirectory '陌生程序') $conflictLog
    try {
        $exitCode = Invoke-SilentProcess $setup $installArguments $setupLog
        if ($exitCode -ne 0) { throw "安装失败，退出码为 $exitCode。" }
        if (-not (Test-Path -LiteralPath $appPath -PathType Leaf)) { throw '安装目录中缺少应用程序。' }
        if (-not (Test-Path -LiteralPath $uninstaller -PathType Leaf)) { throw '安装根目录中缺少卸载器。' }
        Test-InstalledFiles $bin $releaseArchive
        $registration = Get-UninstallRecord CurrentUser Registry64
        $version = (Get-Item -LiteralPath $appPath).VersionInfo.ProductVersion
        if ($null -eq $registration -or $registration.InstallLocation.TrimEnd('\') -ne $installRoot -or
            $registration.DisplayVersion -ne $version -or $registration.UninstallString.Trim('"') -ne $uninstaller) {
            throw '当前用户的卸载登记与安装路径或程序版本不符。'
        }
        if ((Get-UninstallRecord LocalMachine Registry64) -or (Get-UninstallRecord LocalMachine Registry32) -or
            (Test-Path -LiteralPath $commonLink)) { throw '检测到系统级安装登记或快捷方式。' }
        if (-not (Test-Path -LiteralPath $userLink -PathType Leaf)) { throw '开始菜单中缺少应用快捷方式。' }
        $shell = New-Object -ComObject WScript.Shell
        if ($shell.CreateShortcut($userLink).TargetPath -ne $appPath) { throw '开始菜单快捷方式未指向已安装的应用。' }
        Test-UpdateHandoffLock $lockedSetupLog $lockedUninstallLog
        if ($DesktopLauncher) {
            $engine = (Get-Process -Id $PID).Path
            & $DesktopLauncher $engine -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $PSCommandPath `
                -InstalledExecutable $appPath
            if ($LASTEXITCODE -ne 0) { throw '独立桌面中的应用启动检查失败。' }
            Write-Output '已在独立桌面确认应用启动。'
        }

        [void] (New-Item -ItemType Directory -Path $updateBackup, $mixedBackup)
        foreach ($file in Get-ChildItem -LiteralPath $bin -Force -File) {
            Copy-Item -LiteralPath $file.FullName -Destination $updateBackup
        }
        Copy-Item -LiteralPath $appPath -Destination $mixedProgram
        $mixedProgramHash = (Get-FileHash -LiteralPath $mixedProgram -Algorithm SHA256).Hash
        [IO.File]::WriteAllText($userFile, $noteContents)
        [IO.File]::WriteAllText($mixedNote, $noteContents)
    }
    finally {
        if (Test-Path -LiteralPath $uninstaller -PathType Leaf) {
            $exitCode = Invoke-SilentProcess $uninstaller $silent $uninstallLog
            if ($exitCode -ne 0) { throw "卸载失败，退出码为 $exitCode。" }
        }
    }
    if ((Test-Path -LiteralPath $bin) -or (Test-Path -LiteralPath $uninstaller) -or
        (Test-Path -LiteralPath $userLink) -or
        (Get-UninstallRecord CurrentUser Registry64) -or (Get-UninstallRecord CurrentUser Registry32)) {
        throw '卸载后仍存在测试程序目录、开始菜单快捷方式或卸载登记。'
    }
    if (Test-Path -LiteralPath $updateBackup) { throw '卸载后仍存在完整的更新备份。' }
    foreach ($file in $userFile, $mixedNote) {
        if (-not (Test-Path -LiteralPath $file -PathType Leaf) -or [IO.File]::ReadAllText($file) -cne $noteContents) {
            throw "卸载改动了用户文件：$file"
        }
    }
    if (-not (Test-Path -LiteralPath $mixedProgram -PathType Leaf) -or
        (Get-FileHash -LiteralPath $mixedProgram -Algorithm SHA256).Hash -ne $mixedProgramHash) {
        throw '卸载改动了含用户文件的备份目录。'
    }
    Remove-Item -LiteralPath $userFile, $mixedNote, $mixedProgram
    [IO.Directory]::Delete($mixedBackup)
    [IO.Directory]::Delete($installRoot)
    foreach ($log in $setupLog, $uninstallLog, $conflictLog, $lockedSetupLog, $lockedUninstallLog) {
        if (Test-Path -LiteralPath $log -PathType Leaf) { Remove-Item -LiteralPath $log }
    }
    [IO.Directory]::Delete($temporaryDirectory)
    Write-Output '已验证安装目录保护、升级交接、更新包文件、开始菜单、更新备份清理和用户文件保留。'
}
catch {
    Write-Warning "安装验证日志目录：$temporaryDirectory"
    throw
}
