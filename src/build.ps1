param(
    [string]$DevKit = "D:\tools\w64devkit\w64devkit",   # w64devkit（自带 g++ / windres）
    [string]$Build  = "$env:TEMP\ydbuild",
    [string]$Out    = "dist"
)

$ErrorActionPreference = "Stop"
$Repo = Split-Path -Parent $PSScriptRoot            # src/ 的上一级 = 仓库根

if (Test-Path $Build) { Remove-Item -Recurse -Force $Build }
New-Item -ItemType Directory -Force -Path $Build | Out-Null

# 源码
Copy-Item "$PSScriptRoot\main.cpp"    "$Build\main.cpp"
Copy-Item "$PSScriptRoot\stb_image.h" "$Build\stb_image.h"
Copy-Item "$PSScriptRoot\app.ico"     "$Build\app.ico"

# 素材：art/ 里是原始帧，按程序里约定的动作名铺到 assets/
Copy-Item "$Repo\art\sprites" "$Build\assets" -Recurse
Copy-Item "$Repo\art\plants"  "$Build\assets\plants" -Recurse
foreach ($m in @('fall','rest','sleep','pet1','pet2','ledge','leap','swat','pounce','reach','jump','stalk','tailcan','pee','swing','flung')) {
    Copy-Item "$Repo\art\moves\$m" "$Build\assets\$m" -Recurse
}
Copy-Item "$Repo\art\bfly" "$Build\assets\bfly" -Recurse      # 真蝴蝶（花开引蝶）
Copy-Item "$Repo\art\moves\climb" "$Build\assets\wall" -Recurse   # 贴墙攀爬帧在程序里叫 wall

Push-Location $Build
python "$PSScriptRoot\gen_rc.py" assets assets.rc

& "$DevKit\bin\windres.exe" assets.rc -O coff -o assets.res
if ($LASTEXITCODE -ne 0) { Pop-Location; throw "windres failed" }

& "$DevKit\bin\g++.exe" -std=c++17 -O2 -mwindows -municode -s main.cpp assets.res `
    -o pet.exe -ldwmapi -lgdi32 -luser32 -ladvapi32 -lshell32 -lwinmm -lwinhttp `
    -static -static-libgcc -static-libstdc++
if ($LASTEXITCODE -ne 0) { Pop-Location; throw "g++ failed" }

Pop-Location

$outDir = Join-Path $Repo $Out
New-Item -ItemType Directory -Force -Path $outDir | Out-Null
Copy-Item "$Build\pet.exe" (Join-Path $outDir "窗口园丁.exe") -Force

$f = Get-Item (Join-Path $outDir "窗口园丁.exe")
Write-Output ("built: {0}  {1:N0} bytes" -f $f.FullName, $f.Length)
