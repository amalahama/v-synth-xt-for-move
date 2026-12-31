$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$srcMod = Join-Path $root "src\module"
$dspSo = "c:\Users\amala\OneDrive\ANTIGRAVITY\VXT_move\vxt-module\dist\vxt\dsp.so"
$stage = Join-Path $root "dist\_stage\vxt"
$tarOut = Join-Path $root "dist\vxt-module.tar.gz"

if (-not (Test-Path $dspSo)) { throw "dsp.so not found at $dspSo" }
if (Test-Path (Join-Path $root "dist\_stage")) { Remove-Item (Join-Path $root "dist\_stage") -Recurse -Force }
New-Item -ItemType Directory -Force -Path $stage | Out-Null

# Stage clean Schwung module tarball (NO roms/, NO firmware, NO config.json, NO cache/)
Copy-Item $dspSo "$stage\dsp.so" -Force
Copy-Item "$srcMod\module.json" "$stage\module.json" -Force
Copy-Item "$srcMod\ui.js" "$stage\ui.js" -Force
Copy-Item "$srcMod\web_ui.html" "$stage\web_ui.html" -Force
Copy-Item "$srcMod\help.json" "$stage\help.json" -Force
if (Test-Path "$root\LICENSE") { Copy-Item "$root\LICENSE" "$stage\LICENSE" -Force }

if (Test-Path $tarOut) { Remove-Item $tarOut -Force }
tar -czf $tarOut -C (Join-Path $root "dist\_stage") vxt
if ($LASTEXITCODE -ne 0) { throw "tar failed" }
Remove-Item (Join-Path $root "dist\_stage") -Recurse -Force

Write-Host "Release tarball ready: $tarOut"
tar -tzf $tarOut
Get-Item $tarOut | Select-Object Name, Length
