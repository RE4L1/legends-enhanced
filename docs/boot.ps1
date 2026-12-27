# RLPACK-BOOT: Legendary Upgrade boot script  (https://github.com/RE4L1/legends-enhanced)
# Two ways to run it from Steam's launch options (both end with  #RLPACK %command%):
#   powershell -c "irm https://re4l1.github.io/legends-enhanced|iex"   fetched on every launch (needs internet)
#   the longer line in the README, which runs a cached copy (%LOCALAPPDATA%\rlpack.ps1) and also works offline.
# It makes sure the pinned launcher release is present and verified, runs it (which installs the pack if needed and
# starts the game), and after the game has closed refreshes itself from GitHub Pages for the next launch.
$ErrorActionPreference = 'Stop'; $ProgressPreference = 'SilentlyContinue'
try { Set-ExecutionPolicy -Scope Process Bypass -Force } catch {}   # this process only: lets the launcher's .ps1 files run
Add-Type -Name B -Namespace RLBoot -MemberDefinition '[DllImport("kernel32.dll")] public static extern IntPtr GetConsoleWindow(); [DllImport("user32.dll")] public static extern bool ShowWindow(IntPtr h, int n);'
[RLBoot.B]::ShowWindow([RLBoot.B]::GetConsoleWindow(), 0) | Out-Null   # hidden unless there is something to show
$Ver = '1.0.2'
$Sha = '130AE25DFEABB38ECBA16130EBA1595508533D131715935D0B2029F037821B10'
$Url = "https://github.com/RE4L1/legends-enhanced/releases/download/launcher-v$Ver/rlpack-launcher-$Ver.zip"
$Self = 'https://re4l1.github.io/legends-enhanced/boot.ps1'
$Root = Join-Path $env:LOCALAPPDATA 'RLMergedPack'; $Dir = "$Root\launcher-$Ver"; $Zip = "$Dir.zip"

function Test-Launcher { (Test-Path $Zip) -and (Get-FileHash $Zip).Hash -eq $Sha -and (Test-Path "$Dir\launcher.ps1") }
if (-not (Test-Launcher)) {
    [RLBoot.B]::ShowWindow([RLBoot.B]::GetConsoleWindow(), 5) | Out-Null
    Write-Host "Downloading the Legendary Upgrade launcher $Ver ..."
    New-Item -ItemType Directory -Force $Root | Out-Null
    for ($try = 1; $try -le 3 -and -not (Test-Launcher); $try++) {
        try { Invoke-WebRequest -UseBasicParsing $Url -OutFile $Zip } catch { Write-Host $_.Exception.Message -ForegroundColor Yellow }
        if ((Test-Path $Zip) -and (Get-FileHash $Zip).Hash -eq $Sha) { Expand-Archive $Zip $Dir -Force }
        elseif (Test-Path $Zip) { Remove-Item $Zip }
    }
    if (-not (Test-Launcher)) {
        Write-Host 'Could not get a verified launcher (offline, or the download did not match its pinned hash).' -ForegroundColor Red
        Write-Host 'The game will start without the pack.' -ForegroundColor Yellow
        Read-Host 'Press Enter to continue' | Out-Null
        $cl = [Environment]::CommandLine; $i = $cl.IndexOf('#RLPACK')
        if ($i -ge 0 -and $cl.Substring($i + 7).Trim() -match '^"([^"]+)"\s*(.*)$') {
            $sp = @{ FilePath = $Matches[1]; WorkingDirectory = (Split-Path $Matches[1]); PassThru = $true }
            if ($Matches[2]) { $sp.ArgumentList = $Matches[2] }
            (Start-Process @sp).WaitForExit()
        }
        exit 1
    }
}
& "$Dir\launcher.ps1"

# the game has closed: refresh the cached copy for next time (silent; skipped when offline or when run via irm|iex)
if ($PSCommandPath) { try {
    $f = Join-Path $env:LOCALAPPDATA 'rlpack.ps1'
    Invoke-WebRequest -UseBasicParsing $Self -TimeoutSec 15 -OutFile "$f.new"
    if ((Get-Content -Raw "$f.new") -match 'RLPACK-BOOT') { Move-Item -Force "$f.new" $f } else { Remove-Item "$f.new" }
} catch {} }
