[CmdletBinding()]
param(
    [Parameter(Mandatory)] [string] $Executable,
    [string] $CaptureDirectory
)

. (Join-Path $PSScriptRoot native-window-harness.ps1) -Executable $Executable
Add-Type -AssemblyName System.Windows.Forms
if ([System.Windows.Forms.SystemInformation]::HighContrast) {
    Write-Output 'Windows 高对比度已启用，跳过浅色与深色取样。'
    return
}
Add-Type -AssemblyName System.Drawing
Add-Type -ReferencedAssemblies System.Drawing -TypeDefinition @'
using System;
using System.Drawing;
using System.Drawing.Imaging;
using System.Runtime.InteropServices;
using System.Threading;

public static class EasyMarkdownPlainTextAppearance
{
    [StructLayout(LayoutKind.Sequential)]
    private struct Rect { public int Left, Top, Right, Bottom; }

    [StructLayout(LayoutKind.Sequential)]
    private struct MenuBarInfo {
        public int Size;
        public Rect Bounds;
        public IntPtr Menu, SubmenuWindow;
        public uint Focus;
    }

    [DllImport("user32.dll")]
    private static extern bool GetWindowRect(IntPtr window, out Rect bounds);

    [DllImport("user32.dll")]
    private static extern bool GetMenuBarInfo(IntPtr window, int objectId, int item, ref MenuBarInfo info);

    [DllImport("user32.dll")]
    private static extern bool PrintWindow(IntPtr window, IntPtr dc, uint flags);

    [DllImport("user32.dll")]
    private static extern bool RedrawWindow(IntPtr window, IntPtr rect, IntPtr region, uint flags);

    [DllImport("user32.dll")]
    public static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);

    private static Color At(Bitmap image, Rect window, int x, int y) {
        return image.GetPixel(x - window.Left, y - window.Top);
    }

    public static Color[] Sample(IntPtr window, IntPtr find, IntPtr edit, string capture) {
        Rect bounds, findBounds, editBounds;
        var menu = new MenuBarInfo { Size = Marshal.SizeOf(typeof(MenuBarInfo)) };
        var file = new MenuBarInfo { Size = menu.Size };
        const int menuObject = -3; // OBJID_MENU
        if (!GetWindowRect(window, out bounds) || !GetWindowRect(find, out findBounds) ||
            !GetWindowRect(edit, out editBounds) || !GetMenuBarInfo(window, menuObject, 0, ref menu) ||
            !GetMenuBarInfo(window, menuObject, 1, ref file))
            throw new InvalidOperationException("Could not locate the window, its menu bar, or its toolbar buttons.");

        int empty = bounds.Left + (bounds.Right - bounds.Left) * 85 / 100;
        using (var image = new Bitmap(bounds.Right - bounds.Left, bounds.Bottom - bounds.Top)) {
            for (int attempt = 0; attempt < 10; ++attempt) {
                RedrawWindow(window, IntPtr.Zero, IntPtr.Zero, 0x0585); // frame, children, erase, invalidate and paint now
                using (var graphics = Graphics.FromImage(image)) {
                    graphics.Clear(Color.Magenta);
                    var dc = graphics.GetHdc();
                    try { PrintWindow(window, dc, 2); }
                    finally { graphics.ReleaseHdc(dc); }
                }
                var colors = new[] {
                    At(image, bounds, empty, (menu.Bounds.Top + menu.Bounds.Bottom) / 2),
                    At(image, bounds, (file.Bounds.Left + file.Bounds.Right) / 2, file.Bounds.Top + 2),
                    At(image, bounds, empty, (findBounds.Top + findBounds.Bottom) / 2),
                    At(image, bounds, (findBounds.Left + findBounds.Right) / 2, findBounds.Bottom - 5),
                    At(image, bounds, (editBounds.Left + editBounds.Right) / 2, editBounds.Bottom - 5),
                };
                if (Array.TrueForAll(colors, color => color.ToArgb() != Color.Magenta.ToArgb()) &&
                    Array.Exists(colors, color => color.ToArgb() != Color.Black.ToArgb())) {
                    if (!String.IsNullOrEmpty(capture)) image.Save(capture, ImageFormat.Png);
                    return colors;
                }
                Thread.Sleep(30);
            }
        }
        throw new InvalidOperationException("The window did not render its menu and toolbar on the isolated desktop.");
    }
}
'@

function Set-PlainTextAppearance([Diagnostics.Process] $App, [IntPtr] $Window, [int] $Selection) {
    [EasyMarkdownNativeChecks]::Post($Window, $wmCommand, 1019, [IntPtr]::Zero)
    $dialog = Wait-ForWindow $App $dialogClass (-join [char[]](0x8BBE, 0x7F6E))
    $selector = Wait-For $App '外观选项' { Get-VisibleControl $dialog 4401 }
    [void] [EasyMarkdownNativeChecks]::Send($selector, 0x014E, $Selection, 0) # CB_SETCURSEL
    Click-Control $App $dialog $acceptDialog '应用外观'
    [void] (Wait-For $App '设置窗口关闭' { -not [EasyMarkdownNativeChecks]::IsWindow($dialog) })
    [void] [EasyMarkdownNativeChecks]::Send($Window, 0, 0, 0)
}

$codec = [Text.UTF8Encoding]::new($false)
$sample = ('0' * 64) + '  EasyMarkdown-windows-x64.zip' + "`r`n" + ('1' * 64) + '  EasyMarkdown-windows-x64-setup.exe' + "`r`n"
$document = Join-Path $env:EASYMARKDOWN_TEST_DATA 'SHA256SUMS.txt'
[IO.File]::WriteAllText($document, $sample, $codec)
[IO.File]::WriteAllText($testPreferences, "version=1`nlanguage=zh-Hans`nappearance=system`n", $codec)
$personalization = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Themes\Personalize'
$systemMode = Get-ItemPropertyValue -LiteralPath $personalization -Name AppsUseLightTheme -ErrorAction SilentlyContinue
$systemDark = $null -ne $systemMode -and $systemMode -eq 0
if ($CaptureDirectory) { $CaptureDirectory = (Resolve-Path -LiteralPath $CaptureDirectory).ProviderPath }

$dpiContext = [EasyMarkdownPlainTextAppearance]::SetThreadDpiAwarenessContext([IntPtr](-4)) # Per-Monitor V2
Assert-That ($dpiContext -ne [IntPtr]::Zero) '无法取得原生窗口的物理坐标。'
$app = $null
try {
    $app = Start-TestApp $document
    $window = Wait-ForWindow $app $mainClass ([IO.Path]::GetFileName($document) + ' ' + [char]0x2014 + ' EasyMarkdown')
    $editor = Wait-For $app '只读原文' { Get-VisibleControl $window $sourceControl }
    Assert-That (([EasyMarkdownNativeChecks]::ClassName($editor) -eq 'Scintilla') -and
        ([EasyMarkdownNativeChecks]::Send($editor, $sciGetReadOnly, 0, 0) -ne 0)) '校验文件未进入只读原文。'
    Assert-EditorText $editor $sample
    $find = Wait-For $app '查找按钮' { Get-VisibleControl $window 230 }
    $edit = Wait-For $app '编辑按钮' { Get-VisibleControl $window 231 }
    $surfaces = @('菜单栏背景', '文件菜单标题', '工具栏背景', '查找按钮', '编辑按钮')
    $expectDark = @($systemDark, $false, $true, $systemDark)
    $stages = @('startup-system', 'light', 'dark', 'restored-system')
    $mismatches = foreach ($step in 0..3) {
        if ($step -gt 0) { Set-PlainTextAppearance $app $window ($step % 3) }
        $dark = $expectDark[$step]
        $label = $stages[$step]
        $editorColor = [EasyMarkdownNativeChecks]::Send($editor, 2482, 32, 0) # SCI_STYLEGETBACK for STYLE_DEFAULT
        $editorUsesDark = ($editorColor -band 0xFF) -lt 128
        Assert-That ($editorUsesDark -eq $dark) "原文配色未切换到 $label。"
        $capture = if ($CaptureDirectory) { Join-Path $CaptureDirectory "plain-text-$label.png" } else { '' }
        $colors = [EasyMarkdownPlainTextAppearance]::Sample($window, $find, $edit, $capture)
        for ($index = 0; $index -lt $colors.Length; ++$index) {
            $pixel = $colors[$index]
            $value = '{0} #{1:X2}{2:X2}{3:X2}' -f $surfaces[$index], $pixel.R, $pixel.G, $pixel.B
            Write-Host "$label $value"
            if (($pixel.GetBrightness() -lt 0.5) -ne $dark) { "$label $value" }
        }
    }
    Assert-That (-not $mismatches) "只读原文周边的配色与正文不一致：$($mismatches -join '、')。"
    [EasyMarkdownNativeChecks]::Post($window, $wmClose, 0, [IntPtr]::Zero)
    Assert-CleanExit $app
    Write-Output '通过只读原文的跟随系统启动、浅色、深色和恢复跟随系统检查。'
}
finally {
    if ($app) { Dispose-TestApp $app }
    [void] [EasyMarkdownPlainTextAppearance]::SetThreadDpiAwarenessContext($dpiContext)
}
