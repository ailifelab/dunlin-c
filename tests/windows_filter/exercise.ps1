$ErrorActionPreference='Stop'
Add-Type 'using System; using System.Runtime.InteropServices; public class FixtureUI { [DllImport("user32.dll")] public static extern bool PostMessage(IntPtr w, uint m, IntPtr wp, IntPtr lp); }'
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes
$p='C:\DunlinFilterFixture\marked.txt'
$base='C:\DunlinFilterBuild'
$broker=Start-Process "$base\review.exe" -PassThru -RedirectStandardOutput "$base\review.log" -RedirectStandardError "$base\review.err"
Start-Sleep -Milliseconds 500
if($broker.HasExited){throw (Get-Content "$base\review.err")}
try {
foreach($case in @('cmd-write','script-delete','desktop-delete','desktop-write','cmd-delete','script-write')){
foreach($allow in @($false,$false,$true)){
 $before=[IO.File]::ReadAllBytes($p)
 switch($case){
 'cmd-write' {$exe='cmd';$arg="/d /c echo cli>$p"}
 'cmd-delete' {$exe='cmd';$arg="/d /c del $p"}
 'script-delete' {$exe='powershell';$arg="-NoProfile -Command [IO.File]::Delete('$p')"}
 'script-write' {$exe='powershell';$arg="-NoProfile -Command [IO.File]::WriteAllText('$p','script')"}
 'desktop-delete' {$exe="$base\desktop.exe";$arg='delete'}
 'desktop-write' {$exe="$base\desktop.exe";$arg='write'}
 }
 $actor=Start-Process $exe -ArgumentList $arg -PassThru
 $clicks=0
 do {
 $condition=New-Object Windows.Automation.PropertyCondition([Windows.Automation.AutomationElement]::ProcessIdProperty,$broker.Id)
 $end=[datetime]::Now.AddSeconds(6)
 do {
 $win=[Windows.Automation.AutomationElement]::RootElement.FindFirst([Windows.Automation.TreeScope]::Children,$condition)
 if(!$win){Start-Sleep -Milliseconds 100}
 }while(!$win -and [datetime]::Now -lt $end)
 if(!$win){throw "no prompt $case"}
 $all=$win.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)
 $text=($all|ForEach-Object {$_.Current.Name}) -join ' '
 if(!$text.Contains($p) -or !$text.Contains('Risk:')){throw "wrong prompt $text"}
 $id=if($allow){'6'}else{'7'}
 $button=$all|Where-Object {$_.Current.AutomationId -eq $id}|Select-Object -First 1
 if(!$button){throw "missing dialog button $id"}
 [void][FixtureUI]::PostMessage([IntPtr]$win.Current.NativeWindowHandle,273,[IntPtr][int]$id,[IntPtr]::Zero)
 $clicks++
 if($clicks -gt 6){throw "too many prompts $case"}
 }while(!$actor.WaitForExit(1200))
 if(!$allow -and [Convert]::ToBase64String([IO.File]::ReadAllBytes($p)) -ne [Convert]::ToBase64String($before)){throw 'denied mutation'}
 if($allow -and $case.EndsWith('write') -and [Convert]::ToBase64String([IO.File]::ReadAllBytes($p)) -eq [Convert]::ToBase64String($before)){throw 'missing write'}
 if($allow -and $case.EndsWith('delete') -and (Test-Path $p)){throw 'missing deletion'}
 Write-Output "PASS $case allow=$allow $text"
 if($allow -and $case.EndsWith('delete')){
 fltmc unload DunlinFixture | Out-Null
 [IO.File]::WriteAllBytes($p,$before)
 fltmc load DunlinFixture | Out-Null
 $broker.WaitForExit(3000)|Out-Null
 $broker=Start-Process "$base\review.exe" -PassThru
 Start-Sleep -Milliseconds 350
 }
}
}
}finally{if(!$broker.HasExited){$broker.Kill()}}
