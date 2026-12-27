# Builds the release archives in dist\, each laid out to be extracted into the game folder:
#   HFTR-ModMenu.zip                 the host: Bin64\dinput8.dll, Bin64\hfmod\hfbridge.dll, README
#   HFTR-Module-<Name>.zip           one per feature module: Bin64\hfmod\plugins\hftr_<name>.dll
#                                    (+ Mods\hftr_<name>\ when the module ships game data)
$root = Split-Path $PSScriptRoot -Parent
$dist = Join-Path $root 'dist'
Remove-Item $dist -Recurse -Force -ErrorAction SilentlyContinue
function Zip($name, $stage) {
    $zip = Join-Path $dist "$name.zip"
    Compress-Archive -Path "$stage\*" -DestinationPath $zip
    Get-ChildItem $stage -Recurse -File | ForEach-Object { '  {0,9}  {1}' -f $_.Length, $_.FullName.Substring($stage.Length + 1) }
    "zip: $zip"
}
$stage = Join-Path $dist 'stage\HFTR-ModMenu'
New-Item -ItemType Directory -Force "$stage\Bin64\hfmod\plugins" | Out-Null
Copy-Item "$root\build\loader\dinput8.dll" "$stage\Bin64"
Copy-Item "$root\build\hfbridge.dll" "$stage\Bin64\hfmod"
Copy-Item "$root\dist-readme.txt" "$stage\README-HFTR-ModMenu.txt"
Zip 'HFTR-ModMenu' $stage

$titles = @{ hftr_timesplitters2 = 'TimeSplitters2'; hftr_flycam = 'FlyCam'; hftr_cheats = 'ExtendedCheats'; hftr_spawner = 'Spawner'; hftr_missions = 'Missions' }
foreach ($dll in Get-ChildItem "$root\build\plugins\hftr_*.dll") {
    $id = $dll.BaseName
    $title = if ($titles[$id]) { $titles[$id] } else { $id }
    $stage = Join-Path $dist "stage\HFTR-Module-$title"
    New-Item -ItemType Directory -Force "$stage\Bin64\hfmod\plugins" | Out-Null
    Copy-Item $dll.FullName "$stage\Bin64\hfmod\plugins"
    if (Test-Path "$root\build\moddata\$id") { New-Item -ItemType Directory -Force "$stage\Mods" | Out-Null; Copy-Item "$root\build\moddata\$id" "$stage\Mods\$id" -Recurse }
    $readme = Join-Path $root "docs\modules\$id.txt"
    if (Test-Path $readme) { Copy-Item $readme "$stage\README-HFTR-$title.txt" }
    Zip "HFTR-Module-$title" $stage
}
Remove-Item (Join-Path $dist 'stage') -Recurse -Force
