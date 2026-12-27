# Smoke test for hfctl + hfbridge against a RUNNING game (start one with `build\hfctl.exe launch`).
# Exercises real engine operations and the error paths; prints PASS/FAIL per check, exit code = failures.
$hf = Join-Path $PSScriptRoot '..\build\hfctl.exe'
$script:fail = 0
function Check($name, [scriptblock]$test) {
    $ok = $false
    try { $ok = [bool](& $test) } catch { $ok = $false }
    if ($ok) { "PASS  $name" } else { "FAIL  $name"; $script:fail++ }
}
function Hf { $out = & $hf @args 2>&1 | Out-String; [pscustomobject]@{ rc = $LASTEXITCODE; out = $out } }

Check 'ping'                         { (Hf ping).out -match 'pong' }
Check 'status: supported build'      { (Hf status).out -match 'build_supported=1' }
Check 'status: console resolved'     { (Hf status).out -match 'cvars=\d{4}' }
Check 'window is 426x240 or 640x360' { (& $hf window | Out-String) -match 'client=(426x240|640x360|854x480)' }
Check 'window is not fullscreen'     { (& $hf window | Out-String) -match 'covers_monitor=0' }
Check 'cvar get r_Width is int'      { $r = Hf cvar get r_Width; $r.rc -eq 0 -and $r.out -match 'type=int' -and $r.out -match 'value=\d+' }
Check 'cvar list returns >1000'      { ((& $hf cvar list) | Measure-Object).Count -gt 1000 }
Check 'cvar set round-trip'          {
    $orig = ((Hf cvar get r_DisplayInfo).out | Select-String 'value=(\d+)').Matches[0].Groups[1].Value
    $new = if ($orig -eq '0') { '1' } else { '0' }
    $a = (Hf cvar set r_DisplayInfo $new).out -match "after=$new"
    $b = (Hf cvar set r_DisplayInfo $orig).out -match "after=$orig"
    $a -and $b }
Check 'cmd list has handlers'        { (& $hf cmd list goto | Out-String) -match "goto\t0x00000002\texe\+88E410" }
Check 'exec echo returns output'     { (Hf exec echo hfctl_smoke_test).out -match 'hfctl_smoke_test' }
Check 'exec version'                 { (Hf exec version).out -match 'Product version: 1\.0\.0\.1' }
Check 'view returns coordinates'     { (Hf view).out -match 'pos=-?\d+\.\d+ -?\d+\.\d+ -?\d+\.\d+' }
Check 'devmode query'                { (Hf devmode).out -match 'effective=[01]' }
Check 'mem read exe header'          { (Hf mem read exe+0 2).out -match ' 4D 5A' }
Check 'error: unknown cvar -> rc 2'  { $r = Hf cvar get no_such_cvar_xyz; $r.rc -eq 2 -and $r.out -match 'not_found' }
Check 'error: unknown verb -> rc 2'  { $r = Hf frobnicate; $r.rc -eq 2 -and $r.out -match 'unsupported' }
Check 'error: bad address -> rc 2'   { $r = Hf mem read 10 8; $r.rc -eq 2 -and $r.out -match 'unreadable' }
Check 'ent count > 100'              { (Hf ent count).out -match 'entities=\d{3,}' -and (Hf ent count).out -match 'non_centity_slots=0' }
Check 'ent list filter'              { (Hf ent list Light 5).out -match 'Light' }
Check 'ent info missing -> rc 2'     { $r = Hf ent info no_such_entity_xyz; $r.rc -eq 2 -and $r.out -match 'not_found' }
Check 'overlay hooked, no error'     { $o = (Hf overlay).out; $o -match 'hooked=1' -and $o -match 'active=1' -and $o -match "error=\s*$" }
Check 'overlay sees frames'          { $a = [int]((Hf overlay).out | Select-String 'frames_seen=(\d+)').Matches[0].Groups[1].Value; Start-Sleep 1; $b = [int]((Hf overlay).out | Select-String 'frames_seen=(\d+)').Matches[0].Groups[1].Value; $b -gt $a }
Check 'perf stats'                   { (Hf perf 2).out -match 'avg_fps=\d+' }
Check 'menu show + navigate'         { Hf menu show | Out-Null; 1..4 | ForEach-Object { Hf menu key back | Out-Null }; $s = (Hf menu show).out; $d = (Hf menu key down).out; $h = (Hf menu hide).out; $c0 = ($s | Select-String 'cursor=(\d+)').Matches[0].Groups[1].Value; $c1 = ($d | Select-String 'cursor=(\d+)').Matches[0].Groups[1].Value; $s -match 'visible=1' -and $s -match 'page=Main' -and $c0 -ne $c1 -and $h -match 'visible=0' }
Check 'menu drawn while visible'     { Hf menu show | Out-Null; $a = [int]((Hf overlay).out | Select-String 'frames_drawn=(\d+)').Matches[0].Groups[1].Value; Start-Sleep 1; $b = [int]((Hf overlay).out | Select-String 'frames_drawn=(\d+)').Matches[0].Groups[1].Value; Hf menu hide | Out-Null; $b -gt $a }
Check 'plugin loaded + verb works'   { (Hf plugin list).out -match 'sample.dll' -and (Hf sample r_Width).out -match 'r_Width=\d+' }
Check 'plugin unload/reload'         { $u = (Hf plugin unload sample).out; $gone = (Hf sample).rc -eq 2; $l = (Hf plugin load sample.dll).out; $u -match 'unloaded' -and $gone -and $l -match 'loaded' -and (Hf sample).rc -eq 0 }
Check 'pak ls lists scripts'         { (Hf pak ls scripts).out -match 'common.lua' }
Check 'pak head reads packed file'   { (Hf pak head buildinfo.txt).out -match 'BuildNumber=781467' }
Check 'pak missing file -> rc 2'     { $r = Hf pak size no/such/file.xyz; $r.rc -eq 2 -and $r.out -match 'not_found' }
Check 'player lookup or no_player'   { $r = Hf player; ($r.rc -eq 0 -and $r.out -match 'class=Player') -or ($r.rc -eq 2 -and $r.out -match 'no_player') }
Check 'winlock holds 854x480'        { $l = (Hf winlock lock 854x480).out; $l -match 'client=854x480' -and $l -match 'lock=854x480' }
Check 'lua arithmetic'               { (Hf lua 1+1).out.Trim() -eq '2' -and (Hf lua _VERSION).out -match 'Lua 5.1' }
Check 'lua syntax error -> rc 2'     { $r = Hf lua 'this is not lua'; $r.rc -eq 2 -and $r.out -match "expected near" }
Check 'lua sees script binds'        { (Hf lua 'type(System.GetEntityByName)').out -match 'function' }
Check 'lua bind probe -> native'     { (Hf lua '__hf_bindinfo(System.GetEntityByName)').out -match 'exe\+14BC6B0' }
Check 'plugin lua_exec'              { (Hf sample lua 6*7).out.Trim() -eq '42' }
Check 'patch limiter on/off'         { $on = (Hf patch limiter on).out; $l = (Hf patch list).out; $off = (Hf patch limiter off).out; $l2 = (Hf patch list).out; $on -match 'sleeping' -and $l -match 'limiter.main' -and $l -match 'limiter.render' -and $off -match 'original' -and $l2 -notmatch 'limiter.main' }
Check 'player health via actor'      { $r = Hf player; ($r.rc -eq 2) -or ($r.out -match 'health=\d+' -and $r.out -match 'max_health=\d+') }
Check 'ent info shows extensions'    { $r = Hf player; ($r.rc -eq 2) -or ((Hf ent info Dude).out -match 'actor=0x[0-9A-F]+ vtbl=exe\+20937D0') }
Check 'input listener + injection'   { $st = (Hf input status).out; Hf menu hide | Out-Null; $k = (Hf input key f2).out; $v1 = (Hf menu state).out; Hf input key f2 | Out-Null; $v0 = (Hf menu state).out; $st -match 'listener=1' -and $k -match 'posted' -and $v1 -match 'visible=1' -and $v0 -match 'visible=0' }
Check 'input unknown key -> rc 2'    { $r = Hf input key no_such_key_xyz; $r.rc -eq 2 }
Check 'call primitive (virtual)'     { $con = ((Hf status).out | Select-String 'console=0x([0-9A-F]+)').Matches[0].Groups[1].Value; (Hf call v $con 37).out -match 'low32=\d{4}' }
Check 'weapon read/tune/reset'       { $w = Hf weapon; if ($w.rc -eq 2) { $w.out -match 'no_weapon' } else { $d = [int](($w.out | Select-String '(?m)^damage=(\d+)').Matches[0].Groups[1].Value); $s = (Hf weapon set damage ($d + 7)).out; $r = (Hf weapon reset).out; $a = (Hf weapon).out; $s -match ("after=" + ($d + 7)) -and $r -match 'restored=1' -and $a -match ('(?m)^damage=' + $d + '[^0-9]') } }
Check 'mod list (CryPak mods)'       { $m = Hf mod list; $m.rc -eq 0 -and $m.out -match 'registered\s+engine' }
Check 'detach then re-attach'        { $d = Hf detach; Start-Sleep -Milliseconds 1500; $d.out -match 'detaching' -and (Hf ping).out -match 'pong' }
"`n$($script:fail) failure(s)"
exit $script:fail
