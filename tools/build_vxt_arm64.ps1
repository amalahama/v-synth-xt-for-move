$ErrorActionPreference = "Stop"
$ws = "c:\Users\amala\OneDrive\ANTIGRAVITY\VXT_move"
$src = "$ws\vsynth-emu\plugin\Source"
$espRoot = "$ws\vxt-esp-src\crates\esp-native"
$upstream = "$espRoot\upstream"
$asmjitSrc = "$upstream\asmjit\src"
$mod = "$ws\vxt-module"
$outXt = "$ws\bench\build_arm64"
$outEsp = "$ws\bench\build_arm64_esp"
$outMod = "$mod\build_arm64"
$dist = "$mod\dist\vxt"
New-Item -ItemType Directory -Force -Path $outXt, $outMod, $dist, "$dist\roms" | Out-Null

$zig = (Get-Command zig -ErrorAction SilentlyContinue).Source
if (-not $zig) {
    $candidates = @(
        "$env:LOCALAPPDATA\Microsoft\WinGet\Links\zig.exe",
        (Get-ChildItem "$env:LOCALAPPDATA\Microsoft\WinGet\Packages" -Filter "zig.exe" -Recurse -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty FullName)
    )
    $zig = $candidates | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
}
if (-not $zig) { throw "zig not found" }
Write-Host "Using zig: $zig"

$target = "aarch64-linux-gnu.2.28"
$xtFlags = @("-target", $target, "-std=c++20", "-O3", "-mcpu=cortex_a72", "-ffp-contract=off", "-fPIC", "-DNDEBUG", "-I$src", "-I$mod", "-I$espRoot\shim")

# 1. Compile any new vsynth-emu objects (reuses the 60 cached ones in bench/build_arm64!)
$xtFiles = Get-Content "$mod\sources_vxt.txt" | Where-Object { $_.Trim() -ne "" -and -not $_.StartsWith("#") }
$xtObjs = @()
foreach ($f in $xtFiles) {
    $cpp = Join-Path $src $f
    $obj = Join-Path $outXt ($f -replace '\.cpp$', '.o')
    $xtObjs += $obj
    if (-not (Test-Path $obj) -or (Get-Item $cpp).LastWriteTime -gt (Get-Item $obj).LastWriteTime) {
        Write-Host "  CC $f"
        & $zig c++ @xtFlags -c $cpp -o $obj
        if ($LASTEXITCODE -ne 0) { throw "Failed compiling $f" }
    }
}

# 2. Reuse all 60 cached esp-native + asmjit ARM64 objects
$espObjs = Get-ChildItem "$outEsp\*.o" | Where-Object { $_.Name -ne "vxt_bench_esp.o" } | Sort-Object Name | Select-Object -ExpandProperty FullName
if ($espObjs.Count -lt 58) { throw "Missing cached esp-native objects in $outEsp - run bench/build_esp_arm64.ps1 first" }

# 3. Compile dsp_plugin.cpp and link dsp.so
$plugObj = Join-Path $outMod "dsp_plugin.o"
Write-Host "  CC dsp_plugin.cpp"
& $zig c++ @xtFlags -c "$mod\dsp_plugin.cpp" -o $plugObj
if ($LASTEXITCODE -ne 0) { throw "Failed compiling dsp_plugin.cpp" }

Write-Host "  LD dsp.so"
& $zig c++ -target $target -O3 -shared -fPIC "-Wl,-z,nodelete" $xtObjs $espObjs $plugObj -o "$dist\dsp.so" -lpthread -lm
if ($LASTEXITCODE -ne 0) { throw "Failed linking dsp.so" }

Copy-Item "$mod\module.json" "$dist\module.json" -Force
Copy-Item "$mod\ui.js" "$dist\ui.js" -Force
Copy-Item "$mod\web_ui.html" "$dist\web_ui.html" -Force

# Stage ROM + factory disk image (not committed to git)
$fwUnpacked = "$ws\firmware\unpacked"
if (Test-Path "$fwUnpacked\V-SynthXT.rom.2.bin") {
    Copy-Item "$fwUnpacked\V-SynthXT.rom.2.bin" "$dist\roms\V-SynthXT.rom.2.bin" -Force
}
if (Test-Path "$fwUnpacked\V-SynthXTDiskImage.bin.0.bin") {
    Copy-Item "$fwUnpacked\V-SynthXTDiskImage.bin.0.bin" "$dist\roms\V-SynthXTDiskImage.bin.0.bin" -Force
}

Write-Host "DONE! Schwung module package ready at: $dist"
Get-ChildItem $dist | Select-Object Name, Length
