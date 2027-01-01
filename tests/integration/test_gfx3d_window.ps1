param(
    [Parameter(Mandatory=$true)][string]$Markk,
    [Parameter(Mandatory=$true)][string]$WorkDir
)

# test_gfx3d_window.ps1 - MKOD 1.0.7: the real window of every backend.
#
# Builds tests\graphics\gfx3d_window_test.mkod, opens a real window on each
# backend that can start on this machine and captures its pixels from the
# screen. The window draws a green skybox with a red quad over it, so an empty
# (black or blank) window is a failure. The captured PNGs land in the work dir.

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

Add-Type -AssemblyName System.Drawing
Add-Type -AssemblyName System.Windows.Forms

Add-Type @"
using System;
using System.Runtime.InteropServices;
public static class MkWin {
    [StructLayout(LayoutKind.Sequential)] public struct RECT { public int Left, Top, Right, Bottom; }
    [StructLayout(LayoutKind.Sequential)] public struct POINT { public int X, Y; }
    [DllImport("user32.dll")] public static extern bool GetClientRect(IntPtr hWnd, out RECT rect);
    [DllImport("user32.dll")] public static extern bool ClientToScreen(IntPtr hWnd, ref POINT point);
    [DllImport("user32.dll")] public static extern bool SetForegroundWindow(IntPtr hWnd);
    [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr hWnd, int cmd);
    [DllImport("user32.dll")] public static extern bool SetProcessDPIAware();
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] public static extern IntPtr FindWindowW(string cls, string title);
}
"@

try { [MkWin]::SetProcessDPIAware() | Out-Null } catch { }

New-Item -ItemType Directory -Force -Path $WorkDir | Out-Null
$cache = Join-Path $WorkDir 'cache'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$source = Join-Path $root 'tests\graphics\gfx3d_window_test.mkod'
if (-not (Test-Path -LiteralPath $source)) { throw "missing test program: $source" }

$exe = Join-Path $WorkDir 'gfx3d_window_test.exe'

function Invoke-Build([string]$file, [string[]]$arguments, [string]$cwd) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $file
    $psi.WorkingDirectory = $cwd
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $true
    $quoted = @()
    foreach ($argument in $arguments) {
        if ($argument -match '\s') { $quoted += ('"' + $argument + '"') } else { $quoted += $argument }
    }
    $psi.Arguments = ($quoted -join ' ')
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    $null = $p.Start()
    $out = $p.StandardOutput.ReadToEnd()
    $err = $p.StandardError.ReadToEnd()
    $null = $p.WaitForExit(120000)
    return [pscustomobject]@{ Code = $p.ExitCode; Out = $out; Err = $err }
}

$build = Invoke-Build $Markk @('build', $source, '-o', $exe, '--cache-dir', $cache) $WorkDir
if ($build.Code -ne 0) {
    Write-Error ("gfx3d_window_test.mkod did not build:`n" + $build.Out + "`n" + $build.Err)
    exit 1
}
function Capture-Window([string]$backend) {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $exe
    $psi.WorkingDirectory = $WorkDir
    $psi.Arguments = ('--backend ' + $backend)
    $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    $psi.CreateNoWindow = $false
    $p = New-Object System.Diagnostics.Process
    $p.StartInfo = $psi
    $null = $p.Start()
    $outTask = $p.StandardOutput.ReadToEndAsync()
    $hwnd = [IntPtr]::Zero
    $title = 'MKOD 1.0.7 window test - ' + $backend
    $deadline = (Get-Date).AddSeconds(8)
    while ((Get-Date) -lt $deadline) {
        $found = [MkWin]::FindWindowW([NullString]::Value, $title)
        if ($found -ne [IntPtr]::Zero) { $hwnd = $found; break }
        Start-Sleep -Milliseconds 100
    }
    if ($hwnd -eq [IntPtr]::Zero) {
        try { $p.Kill() } catch { }
        return [pscustomobject]@{ Backend = $backend; Ok = $false; Reason = 'no window'; Out = $outTask.Result }
    }
    $null = [MkWin]::ShowWindow($hwnd, 5)
    $null = [MkWin]::SetForegroundWindow($hwnd)
    Start-Sleep -Milliseconds 1200
    # The first presented frame can arrive after the window is visible, so the
    # capture is retried a few times: a shot taken before the first frame shows
    # the blank window (non-black pixels but neither the green skybox nor the
    # red quad) and would fail under a loaded machine.
    $attempts = 5
    $w = 0; $h = 0
    $green = 0; $red = 0; $nonBlack = 0
    for ($attempt = 1; $attempt -le $attempts; $attempt++) {
        $null = [MkWin]::SetForegroundWindow($hwnd)
        $rect = New-Object MkWin+RECT
        $null = [MkWin]::GetClientRect($hwnd, [ref]$rect)
        $origin = New-Object MkWin+POINT
        $origin.X = 0; $origin.Y = 0
        $null = [MkWin]::ClientToScreen($hwnd, [ref]$origin)
        $w = $rect.Right - $rect.Left
        $h = $rect.Bottom - $rect.Top
        $green = 0; $red = 0; $nonBlack = 0
        if ($w -gt 0 -and $h -gt 0) {
            $bmp = New-Object System.Drawing.Bitmap($w, $h)
            $gfx = [System.Drawing.Graphics]::FromImage($bmp)
            try {
                $gfx.CopyFromScreen($origin.X, $origin.Y, 0, 0, (New-Object System.Drawing.Size($w, $h)))
            } catch { }
            $png = Join-Path $WorkDir ("gfx3d_window_" + $backend + ".png")
            try { $bmp.Save($png, [System.Drawing.Imaging.ImageFormat]::Png) } catch { }
            $stepX = [Math]::Max(1, [int]($w / 64))
            $stepY = [Math]::Max(1, [int]($h / 48))
            for ($y = 0; $y -lt $h; $y += $stepY) {
                for ($x = 0; $x -lt $w; $x += $stepX) {
                    $c = $bmp.GetPixel($x, $y)
                    if ($c.R -gt 8 -or $c.G -gt 8 -or $c.B -gt 8) { $nonBlack += 1 }
                    if ($c.G -gt 140 -and $c.R -lt 80 -and $c.B -lt 80) { $green += 1 }
                    if ($c.R -gt 140 -and $c.G -lt 80 -and $c.B -lt 80) { $red += 1 }
                }
            }
            $gfx.Dispose()
            $bmp.Dispose()
        }
        if (($red -gt 0) -and ($green -gt 0)) { break }
        if ($p.HasExited) { break }
        Start-Sleep -Milliseconds 400
    }
    try { if (-not $p.HasExited) { $p.Kill() } } catch { }
    try { $null = $p.WaitForExit(3000) } catch { }
    $ok = ($red -gt 0) -and ($green -gt 0)
    return [pscustomobject]@{ Backend = $backend; Ok = $ok; Red = $red; Green = $green; NonBlack = $nonBlack; Size = "$w x $h"; Out = $outTask.Result }
}

$failed = 0
$backends = @('dx11', 'dx12', 'vulkan', 'opengl')
foreach ($backend in $backends) {
    $result = Capture-Window $backend
    if ($result.PSObject.Properties.Name -contains 'Reason') {
        Write-Output ("window " + $backend + ": FAILED (" + $result.Reason + ") " + ($result.Out -replace '\s+', ' '))
        $failed += 1
        continue
    }
    $status = if ($result.Ok) { 'ok' } else { 'FAILED' }
    Write-Output ("window " + $backend + ": " + $status + " size=" + $result.Size + " red=" + $result.Red + " green=" + $result.Green + " nonblack=" + $result.NonBlack + " | " + ($result.Out -replace '\s+', ' '))
    if (-not $result.Ok) { $failed += 1 }
}
if ($failed -gt 0) {
    Write-Error ("gfx3d window check failed on " + $failed + " backend(s)")
    exit 1
}
Write-Output 'gfx3d window OK: every available backend showed its real window'

