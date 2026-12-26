# signs in, plays the film and takes pictures of each step. win.ps1 APP OUT URL USER PASSWORD
param([string]$App, [string]$Out, [string]$Url, [string]$User, [string]$Password)
Remove-Item -Recurse -Force "$env:APPDATA/BloodFin" -ErrorAction SilentlyContinue
Add-Type -AssemblyName System.Windows.Forms, System.Drawing
New-Item -ItemType Directory -Force $Out | Out-Null
function Shot($name) {
    $b = [System.Windows.Forms.Screen]::PrimaryScreen.Bounds
    $image = New-Object System.Drawing.Bitmap $b.Width, $b.Height
    [System.Drawing.Graphics]::FromImage($image).CopyFromScreen(0, 0, 0, 0, $image.Size)
    $image.Save("$Out/$name.png")
}
function Keys($keys, $wait) { [System.Windows.Forms.SendKeys]::SendWait($keys); Start-Sleep $wait }
# one key at a time: a build machine draws slowly.
function Write-Keys($text) { foreach ($c in $text.ToCharArray()) { [System.Windows.Forms.SendKeys]::SendWait("$c"); Start-Sleep -Milliseconds 100 } }
$p = Start-Process $App -PassThru -RedirectStandardError "$Out/app.log"
Start-Sleep 8; Shot 1-start
(New-Object -ComObject WScript.Shell).AppActivate($p.Id) | Out-Null
Write-Keys $Url; Keys '{ENTER}' 8; Shot 2-sign-in
Write-Keys $User; Keys '{TAB}' 1; Write-Keys $Password; Keys '{ENTER}' 8; Shot 3-home
Keys '{TAB}' 1; Keys '{ENTER}' 8; Shot 4-playing
Start-Sleep 5; Keys '{TAB}' 1; Shot 5-controls
1..3 | ForEach-Object { Keys '{RIGHT}' 1 }; Start-Sleep 3; Shot 5-sought
Keys 'f' 4; Shot 6-fullscreen
Keys 'f' 3; Keys '{ESC}' 3; Shot 7-back
if ($p.HasExited) { Get-Content "$Out/app.log"; "crashed with $($p.ExitCode)"; exit 1 } else { "still running"; $p.CloseMainWindow() | Out-Null; if (!$p.WaitForExit(5000)) { "did not close"; $p.Kill() } else { "closed with $($p.ExitCode)" } }
$p = Start-Process $App -PassThru
Start-Sleep 8; Shot 8-signed-in-again
$p.Kill()
if (!(Select-String -Quiet -SimpleMatch "`"name`":`"$User`"" "$env:APPDATA/BloodFin/accounts.json")) { "never signed in"; exit 1 }
# the demo server is shared, so only our own has to convert anything.
if ($Url -like '*localhost*') {
    Start-Sleep 2
    $accounts = "$env:APPDATA/BloodFin/accounts.json"
    [IO.File]::WriteAllText($accounts, [IO.File]::ReadAllText($accounts).Replace('"max_mbps":0', '"max_mbps":2'))
    $p = Start-Process $App -PassThru -RedirectStandardError "$Out/converted.log"
    Start-Sleep 8; (New-Object -ComObject WScript.Shell).AppActivate($p.Id) | Out-Null
    Keys '{TAB}' 1; Keys '{ENTER}' 12; Keys '{TAB}' 1; Shot 9-converted
    Keys '{RIGHT}' 1; Keys '{RIGHT}' 6; Shot 9-converted-sought
    1..7 | ForEach-Object { Keys '{LEFT}' 1 }; Start-Sleep 3; Shot 9-converted-start
    if ($p.HasExited) { Get-Content "$Out/converted.log"; "crashed while converting with $($p.ExitCode)"; exit 1 }
    $p.Kill()
    if (Select-String -Quiet "Failed to open" "$Out/converted.log") { Get-Content "$Out/converted.log"; "the converted film didn't play"; exit 1 }
}
Get-Content "$Out/app.log"
