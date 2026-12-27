# Builds build\hfctl.exe, build\hfbridge.dll and build\plugins\*.dll with the installed MSVC toolchain (x64).
# -Only hfctl (or hfbridge, or a plugin name) builds just that target; useful while the bridge DLL
# is injected and therefore locked.
param([string]$Only = '')
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$vs = & "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -property installationPath
$vcvars = Join-Path $vs 'VC\Auxiliary\Build\vcvars64.bat'
$out = Join-Path $root 'build'
New-Item -ItemType Directory -Force $out, "$out\obj", "$out\plugins" | Out-Null
$flags = '/nologo /std:c++17 /O2 /MT /EHsc /W3 /D_CRT_SECURE_NO_WARNINGS /DUNICODE /D_UNICODE'
$flagsMD = $flags -replace '/MT', '/MD'   # host + modules share the C++ runtime (see src\bridge\hfb_api.h)
$bridgeSrc = (Get-ChildItem (Join-Path $root 'src\bridge\*.cpp') | ForEach-Object { "`"$($_.FullName)`"" }) -join ' '
$cmds = @(
    "cl $flagsMD /DHFB_HOST /LD /Fo`"$out\obj\\`" /Fe`"$out\hfbridge.dll`" $bridgeSrc /link /IMPLIB:`"$out\hfbridge.lib`" user32.lib gdi32.lib d3d11.lib dxgi.lib d3dcompiler.lib winmm.lib psapi.lib",
    "cl $flags /Fo`"$out\obj\\`" /Fe`"$out\hfctl.exe`" `"$root\src\hfctl\main.cpp`" /link user32.lib shell32.lib ole32.lib advapi32.lib"
)
New-Item -ItemType Directory -Force "$out\loader" | Out-Null
$cmds += "cl $flags /LD /Fo`"$out\obj\\`" /Fe`"$out\loader\dinput8.dll`" `"$root\src\loader\dinput8.cpp`" /link /NOIMPLIB /NOEXP user32.lib"
# Each folder under src\plugins becomes build\plugins\<name>.dll
$pluginRoot = Join-Path $root 'src\plugins'
if (Test-Path $pluginRoot) {
    foreach ($dir in Get-ChildItem $pluginRoot -Directory) {
        $src = (Get-ChildItem (Join-Path $dir.FullName '*.cpp') | ForEach-Object { "`"$($_.FullName)`"" }) -join ' '
        if ($src) { $cmds += "cl $flagsMD /LD /I`"$root\include`" /I`"$root\src\bridge`" /Fo`"$out\obj\\`" /Fe`"$out\plugins\$($dir.Name).dll`" $src /link /NOIMPLIB /NOEXP `"$out\hfbridge.lib`" user32.lib" }
    }
}
if ($Only) { $cmds = @($cmds | Where-Object { $_ -match [regex]::Escape("\$Only.") }) }
$script = "@echo off`r`ncall `"$vcvars`" >nul`r`n" + (($cmds | ForEach-Object { "$_ || exit /b 1" }) -join "`r`n") + "`r`n"
$bat = Join-Path $out 'obj\build.bat'
Set-Content -Path $bat -Value $script -Encoding ascii
cmd /c "`"$bat`""
if ($LASTEXITCODE -ne 0) { throw "build failed" }
Write-Output "build ok"
