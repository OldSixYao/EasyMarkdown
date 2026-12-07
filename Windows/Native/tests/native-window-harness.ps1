param([Parameter(Mandatory)] [string] $Executable)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'
if ($env:OS -ne 'Windows_NT') { throw 'This check requires a Windows desktop session.' }
if (-not $env:EASYMARKDOWN_TEST_DESKTOP -or -not $env:EASYMARKDOWN_TEST_DATA) { throw 'Run this check through EasyMarkdownIsolatedDesktop.exe.' }
$appPath = (Resolve-Path -LiteralPath $Executable).ProviderPath

Add-Type -TypeDefinition @'
using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Runtime.InteropServices;
using System.Text;

public static class EasyMarkdownNativeChecks
{
    private delegate bool EnumWindowCallback(IntPtr window, IntPtr data);

    [DllImport("user32.dll")]
    private static extern bool EnumWindows(EnumWindowCallback callback, IntPtr data);

    [DllImport("user32.dll")]
    private static extern bool EnumChildWindows(IntPtr parent, EnumWindowCallback callback, IntPtr data);

    [DllImport("user32.dll")]
    private static extern int GetDlgCtrlID(IntPtr window);

    [DllImport("user32.dll")]
    private static extern uint GetWindowThreadProcessId(IntPtr window, out int processId);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetClassName(IntPtr window, StringBuilder name, int capacity);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetWindowText(IntPtr window, StringBuilder text, int capacity);

    [DllImport("user32.dll")]
    public static extern IntPtr GetDlgItem(IntPtr parent, int id);

    [DllImport("user32.dll")]
    public static extern bool IsWindow(IntPtr window);

    [DllImport("user32.dll")]
    public static extern bool IsWindowVisible(IntPtr window);

    [DllImport("user32.dll")]
    public static extern bool IsWindowEnabled(IntPtr window);

    [DllImport("user32.dll")]
    public static extern bool IsIconic(IntPtr window);

    [DllImport("user32.dll")]
    public static extern int GetScrollPos(IntPtr window, int bar);

    [DllImport("user32.dll")]
    public static extern IntPtr GetMenu(IntPtr window);

    [DllImport("user32.dll")]
    public static extern IntPtr GetSubMenu(IntPtr menu, int position);

    [DllImport("user32.dll")]
    public static extern uint GetMenuItemID(IntPtr menu, int position);

    [DllImport("user32.dll")]
    public static extern uint GetMenuState(IntPtr menu, uint item, uint flags);

    [DllImport("user32.dll")]
    private static extern IntPtr GetThreadDesktop(uint thread);

    [DllImport("user32.dll")]
    private static extern IntPtr OpenInputDesktop(uint flags, bool inherit, uint access);

    [DllImport("user32.dll")]
    private static extern bool CloseDesktop(IntPtr desktop);

    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern bool GetUserObjectInformation(IntPtr handle, int index, StringBuilder value,
        uint size, out uint needed);

    [DllImport("kernel32.dll")]
    private static extern uint GetCurrentThreadId();

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);

    [DllImport("user32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern IntPtr SendMessageTimeout(IntPtr window, uint message, IntPtr wParam,
        IntPtr lParam, uint flags, uint timeout, out IntPtr result);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr GlobalAlloc(uint flags, UIntPtr bytes);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern IntPtr GlobalLock(IntPtr handle);

    [DllImport("kernel32.dll")]
    private static extern bool GlobalUnlock(IntPtr handle);

    [DllImport("kernel32.dll")]
    private static extern IntPtr GlobalFree(IntPtr handle);

    private const uint SendFlags = 0x0002 | 0x0020; // SMTO_ABORTIFHUNG | SMTO_ERRORONEXIT
    private const uint SendTimeout = 2000;

    private static string DesktopName(IntPtr desktop)
    {
        const int uoiName = 2;
        var value = new StringBuilder(256);
        uint needed;
        if (desktop != IntPtr.Zero && GetUserObjectInformation(desktop, uoiName, value, (uint)(value.Capacity * 2), out needed))
            return value.ToString();
        return String.Empty;
    }

    public static bool IsIsolatedDesktop(string expected, string priorInput)
    {
        var current = DesktopName(GetThreadDesktop(GetCurrentThreadId()));
        var input = OpenInputDesktop(0, false, 1);
        try {
            var active = DesktopName(input);
            if (String.IsNullOrEmpty(active)) active = priorInput;
            return !String.IsNullOrEmpty(active) && String.Equals(current, expected, StringComparison.OrdinalIgnoreCase) &&
                !String.Equals(current, active, StringComparison.OrdinalIgnoreCase);
        }
        finally { if (input != IntPtr.Zero) CloseDesktop(input); }
    }

    public static string ClassName(IntPtr window)
    {
        var value = new StringBuilder(256);
        GetClassName(window, value, value.Capacity);
        return value.ToString();
    }

    public static string Caption(IntPtr window)
    {
        var value = new StringBuilder(512);
        GetWindowText(window, value, value.Capacity);
        return value.ToString();
    }

    public static IntPtr FindWindow(int processId, string className, string caption)
    {
        var found = IntPtr.Zero;
        EnumWindows(delegate(IntPtr window, IntPtr data) {
            int ownerProcessId;
            GetWindowThreadProcessId(window, out ownerProcessId);
            if (ownerProcessId != processId || !IsWindowVisible(window) || ClassName(window) != className)
                return true;
            if (!String.IsNullOrEmpty(caption) && Caption(window) != caption)
                return true;
            found = window;
            return false;
        }, IntPtr.Zero);
        return found;
    }

    public static IntPtr FindFileNameBox(IntPtr dialog)
    {
        var candidates = new List<IntPtr>();
        IntPtr knownBox = IntPtr.Zero;
        EnumChildWindows(dialog, delegate(IntPtr window, IntPtr data) {
            if (!IsWindowVisible(window) || ClassName(window) != "Edit")
                return true;
            candidates.Add(window);
            if (GetDlgCtrlID(window) != 1148) // Windows common dialog filename box
                return true;
            knownBox = window;
            return false;
        }, IntPtr.Zero);
        if (knownBox != IntPtr.Zero)
            return knownBox;
        return candidates.Count == 1 ? candidates[0] : IntPtr.Zero;
    }

    public static IntPtr FindVisibleChild(IntPtr parent, int id)
    {
        IntPtr found = IntPtr.Zero;
        EnumChildWindows(parent, delegate(IntPtr window, IntPtr data) {
            if (GetDlgCtrlID(window) != id || !IsWindowVisible(window))
                return true;
            found = window;
            return false;
        }, IntPtr.Zero);
        return found;
    }

    public static void Post(IntPtr window, uint message, int wParam, IntPtr lParam)
    {
        PostPointer(window, message, new IntPtr(wParam), lParam);
    }

    public static void PostPointer(IntPtr window, uint message, IntPtr wParam, IntPtr lParam)
    {
        if (!PostMessage(window, message, wParam, lParam))
            throw new Win32Exception(Marshal.GetLastWin32Error());
    }

    public static long Send(IntPtr window, uint message, int wParam, int lParam)
    {
        IntPtr result;
        if (SendMessageTimeout(window, message, new IntPtr(wParam), new IntPtr(lParam),
                SendFlags, SendTimeout, out result) == IntPtr.Zero)
            throw new Win32Exception(Marshal.GetLastWin32Error(), String.Format("Window message {0} failed.", message));
        return result.ToInt64();
    }

    public static void SetText(IntPtr window, string text)
    {
        const uint wmSetText = 0x000C; // User32 marshals this system message across processes.
        var value = Marshal.StringToHGlobalUni(text);
        try {
            IntPtr result;
            if (SendMessageTimeout(window, wmSetText, IntPtr.Zero, value, SendFlags, SendTimeout, out result) == IntPtr.Zero ||
                result == IntPtr.Zero)
                throw new Win32Exception(Marshal.GetLastWin32Error(), "Could not fill the file picker.");
        }
        finally {
            Marshal.FreeHGlobal(value);
        }
    }

    public static void DropFile(IntPtr window, string path)
    {
        const int dropFilesSize = 20;
        const uint movableZeroed = 0x0042; // GMEM_MOVEABLE | GMEM_ZEROINIT
        const uint wmDropFiles = 0x0233;
        var names = Encoding.Unicode.GetBytes(path + "\0\0");
        var handle = GlobalAlloc(movableZeroed, (UIntPtr)(dropFilesSize + names.Length));
        if (handle == IntPtr.Zero)
            throw new Win32Exception(Marshal.GetLastWin32Error());
        try {
            var data = GlobalLock(handle);
            if (data == IntPtr.Zero)
                throw new Win32Exception(Marshal.GetLastWin32Error());
            try {
                Marshal.WriteInt32(data, 0, dropFilesSize); // DROPFILES.pFiles
                Marshal.WriteInt32(data, 16, 1); // DROPFILES.fWide
                Marshal.Copy(names, 0, IntPtr.Add(data, dropFilesSize), names.Length);
            }
            finally { GlobalUnlock(handle); }
            if (!PostMessage(window, wmDropFiles, handle, IntPtr.Zero))
                throw new Win32Exception(Marshal.GetLastWin32Error());
        }
        catch { GlobalFree(handle); throw; }
        // A successful post transfers ownership to the application's DragFinish handler.
    }
}
'@
if (-not [EasyMarkdownNativeChecks]::IsIsolatedDesktop($env:EASYMARKDOWN_TEST_DESKTOP, $env:EASYMARKDOWN_TEST_INPUT_DESKTOP)) {
    throw 'The test is not running on a verified isolated desktop.'
}

$testPreferences = Join-Path $env:EASYMARKDOWN_TEST_DATA preferences.ini
if (-not (Test-Path -LiteralPath $testPreferences)) {
    [IO.File]::WriteAllText($testPreferences, "version=1`nlanguage=zh-Hans`n", [Text.UTF8Encoding]::new($false))
}

$wmClose = 0x0010
$wmCommand = 0x0111
$wmChar = 0x0102
$buttonClick = 0x00F5
$acceptDialog = 1
$cancelDialog = 2
$yesButton = 6
$noButton = 7
$openButton = 201
$sourceControl = 202
$externalNotice = 203
$reloadButton = 204
$readerControl = 205
$outlineControl = 206
$searchField = 207
$searchCount = 210
$editingToolbar = 212
$splitDivider = 213
$save = 1002
$saveAs = 1003
$closeDocument = 1004
$toggleEditor = 1006
$reading = 1008
$fullReading = 1009
$showSource = 1010
$showOutline = 1011
$showSearch = 1012
$split = 1017
$toggleSync = 1018
$makeBold = 1108
$formatJsonXml = 1121
$taskDialogClickButton = 0x0466
$discardChanges = 3002
$sciGetLength = 2006
$sciGetByte = 2007
$sciGetAnchor = 2009
$sciSelectAll = 2013
$sciGoToPosition = 2025
$sciGetCurrentPosition = 2008
$sciSetSelection = 2160
$sciGetFirstVisibleLine = 2152
$sciSetFirstVisibleLine = 2613
$sciGetReadOnly = 2140
$sciGetModify = 2159
$sciCanUndo = 2174
$sciUndo = 2176
$sciNewLine = 2329
$verticalScrollBar = 1
$listGetCount = 0x018B
$listSetSelection = 0x0186
$listSelectionChanged = 0x00010000
$mainClass = 'EasyMarkdown.Native'
$dialogClass = '#32770'

# Keep this script compatible with Windows PowerShell's default script encoding.
$openCaption = -join [char[]](0x6253, 0x5F00, 0x6587, 0x4EF6)
$saveAsCaption = -join [char[]](0x53E6, 0x5B58, 0x4E3A)
$saveFailedCaption = -join [char[]](0x4FDD, 0x5B58, 0x5931, 0x8D25)
$unsavedCaption = -join [char[]](0x672A, 0x4FDD, 0x5B58, 0x7684, 0x66F4, 0x6539)
$draftRestoreCaption = -join [char[]](0x6062, 0x590D, 0x8349, 0x7A3F)
$replaceCaption = -join [char[]](0x66FF, 0x6362, 0x6587, 0x4EF6)
$reloadCaption = -join [char[]](0x91CD, 0x65B0, 0x52A0, 0x8F7D)
$enterEditCaption = -join [char[]](0x5F00, 0x59CB, 0x7F16, 0x8F91)

function Assert-That([bool] $Condition, [string] $Message) {
    if (-not $Condition) { throw $Message }
}

function Wait-For([Diagnostics.Process] $App, [string] $Description, [scriptblock] $Check) {
    $clock = [Diagnostics.Stopwatch]::StartNew()
    while ($clock.Elapsed.TotalSeconds -lt 15) {
        if ($App.HasExited) { throw "EasyMarkdown exited with code $($App.ExitCode) while waiting for $Description." }
        $result = & $Check
        if ($result) { return $result }
        Start-Sleep -Milliseconds 50
    }
    throw "Timed out waiting for $Description."
}

function Wait-ForWindow([Diagnostics.Process] $App, [string] $ClassName, [string] $Caption) {
    Wait-For $App "window '$ClassName $Caption'" {
        $handle = [EasyMarkdownNativeChecks]::FindWindow($App.Id, $ClassName, $Caption)
        if ($handle -ne [IntPtr]::Zero) { $handle }
    }
}

function Choose-FileInDialog([Diagnostics.Process] $App, [IntPtr] $Dialog, [string] $Path) {
    $fileNameBox = Wait-For $App 'the file picker filename box' {
        $handle = [EasyMarkdownNativeChecks]::FindFileNameBox($Dialog)
        if ($handle -ne [IntPtr]::Zero) { $handle }
    }
    [EasyMarkdownNativeChecks]::SetText($fileNameBox, $Path)
    Click-Control $App $Dialog $acceptDialog 'the file picker confirmation button'
}

function Get-VisibleControl([IntPtr] $Parent, [int] $Id) {
    $handle = [EasyMarkdownNativeChecks]::FindVisibleChild($Parent, $Id)
    if ($handle -ne [IntPtr]::Zero) { $handle }
}

function Click-Control([Diagnostics.Process] $App, [IntPtr] $Window, [int] $Id, [string] $Description) {
    $control = Wait-For $App $Description { Get-VisibleControl $Window $Id }
    [EasyMarkdownNativeChecks]::Post($control, $buttonClick, 0, [IntPtr]::Zero)
}

function Choose-Confirmation([Diagnostics.Process] $App, [string] $Caption, [int] $Id) {
    $dialog = Wait-ForWindow $App $dialogClass $Caption
    Click-Control $App $dialog $Id "confirmation button $Id in $Caption"
    [void] (Wait-For $App "the '$Caption' dialog to close" { -not [EasyMarkdownNativeChecks]::IsWindow($dialog) })
}

function Test-IsModified([IntPtr] $Window, [IntPtr] $Editor) {
    $starred = [EasyMarkdownNativeChecks]::Caption($Window).StartsWith('* ', [StringComparison]::Ordinal)
    $modified = [EasyMarkdownNativeChecks]::Send($Editor, $sciGetModify, 0, 0) -ne 0
    Assert-That ($starred -eq $modified) 'The window title and the editor disagree about unsaved changes.'
    return $modified
}

function Assert-EditorText([IntPtr] $Editor, [string] $Expected) {
    $bytes = [Text.Encoding]::UTF8.GetBytes($Expected)
    $length = [EasyMarkdownNativeChecks]::Send($Editor, $sciGetLength, 0, 0)
    Assert-That ($length -eq $bytes.Length) "Scintilla text has $length bytes. Expected $($bytes.Length)."
    for ($index = 0; $index -lt $length; ++$index) {
        $value = [EasyMarkdownNativeChecks]::Send($Editor, $sciGetByte, $index, 0)
        Assert-That (($value -band 255) -eq $bytes[$index]) "Scintilla text differs at UTF-8 offset $index."
    }
}

function Assert-FileBytes([string] $Path, [byte[]] $Expected) {
    Assert-That ([Convert]::ToBase64String([IO.File]::ReadAllBytes($Path)) -ceq [Convert]::ToBase64String($Expected)) 'The file bytes differ from the expected content.'
}

function Start-TestApp([string] $Document) {
    $settings = [Diagnostics.ProcessStartInfo]::new($appPath)
    $settings.UseShellExecute = $false
    if ($Document) { $settings.Arguments = '"' + $Document + '"' }
    return [Diagnostics.Process]::Start($settings)
}

function Start-TestDocuments([string[]] $Documents) {
    $settings = [Diagnostics.ProcessStartInfo]::new($appPath)
    $settings.UseShellExecute = $false
    $settings.Arguments = ($Documents | ForEach-Object { '"' + $_ + '"' }) -join ' '
    return [Diagnostics.Process]::Start($settings)
}

function Dispose-TestApp([Diagnostics.Process] $App) {
    try {
        if (-not $App.HasExited) {
            $App.Kill()
            Assert-That ($App.WaitForExit(5000)) 'The test process did not stop.'
        }
    }
    finally { $App.Dispose() }
}

function Assert-CleanExit([Diagnostics.Process] $App) {
    Assert-That ($App.WaitForExit(5000)) 'The application did not exit after closing the window.'
    Assert-That ($App.ExitCode -eq 0) "EasyMarkdown exited with code $($App.ExitCode)."
}

