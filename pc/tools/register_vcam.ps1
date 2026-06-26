# Installs and registers the Cumalica virtual-camera source DLL.
# Must run ELEVATED (writes to Program Files + HKLM).
#
# The DLL is COPIED to C:\Program Files\Cumalica because the Windows Frame Server
# loads it inside an AppContainer, which cannot read DLLs from a user profile folder
# (that yields E_ACCESSDENIED). Program Files already grants read to app containers.
#
#   powershell -ExecutionPolicy Bypass -File tools\register_vcam.ps1
#   powershell -ExecutionPolicy Bypass -File tools\register_vcam.ps1 -Unregister
param([switch]$Unregister)

$ErrorActionPreference = "Stop"
$installDir = "C:\Program Files\Cumalica"
$installed = Join-Path $installDir "cumalica_vcam.dll"

# Re-launch elevated if needed.
$admin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
         ).IsInRole([Security.Principal.WindowsBuiltinRole]::Administrator)
if (-not $admin) {
    $a = "-ExecutionPolicy Bypass -File `"$PSCommandPath`""
    if ($Unregister) { $a += " -Unregister" }
    Start-Process powershell -Verb RunAs -ArgumentList $a
    return
}

if ($Unregister) {
    if (Test-Path $installed) { regsvr32 /u /s $installed }
    if (Test-Path $installDir) { Remove-Item $installDir -Recurse -Force }
    Write-Host "Unregistered and removed the Cumalica virtual camera."
    return
}

# Locate the freshly built DLL.
$root = Split-Path -Parent $PSScriptRoot
$dll = Get-ChildItem "$root\out" -Recurse -Filter cumalica_vcam.dll -ErrorAction SilentlyContinue |
       Sort-Object LastWriteTime -Descending | Select-Object -First 1 -ExpandProperty FullName
if (-not $dll) { throw "cumalica_vcam.dll not found. Build with -DCUMALICA_USE_MEDIAFOUNDATION=ON first." }

# Stop the Frame Server so it releases any previously-loaded copy of the DLL
# (otherwise the file is locked and the copy below fails). It restarts on demand.
foreach ($svc in 'FrameServerMonitor','FrameServer') {
    try { Stop-Service $svc -Force -ErrorAction Stop } catch {}
}
Start-Sleep -Seconds 1

# Unregister any previous copy, then install + register the new one.
if (Test-Path $installed) { regsvr32 /u /s $installed }
New-Item -ItemType Directory -Force -Path $installDir | Out-Null
Copy-Item $dll $installed -Force
regsvr32 /s $installed

# The app (interactive user) and the Frame Server (session 0, AppContainer) share the
# camera frame through a file-backed mapping in this folder. Grant the user Modify so
# the non-elevated app can write it, and ALL APPLICATION PACKAGES read so the
# AppContainer-hosted source DLL can read it.
icacls $installDir /grant "*S-1-5-32-545:(OI)(CI)M" /grant "*S-1-15-2-1:(OI)(CI)(RX)" | Out-Null

Write-Host "Installed to $installed and registered."
Write-Host "Launch cumalica_gui.exe; 'Cumalica' will appear as a camera in Zoom/Teams/OBS/the Camera app."
