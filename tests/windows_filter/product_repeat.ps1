$ErrorActionPreference='Stop'
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes,System.Windows.Forms
Add-Type 'using System;using System.Runtime.InteropServices;public class UI{[DllImport("user32.dll")]public static extern bool PostMessage(IntPtr w,uint m,IntPtr wp,IntPtr lp);[DllImport("user32.dll")]public static extern bool SetForegroundWindow(IntPtr w);}'
$b='C:\DunlinProductBuild'
$dir=Join-Path $b ('case-'+[guid]::NewGuid().ToString('N'));mkdir $dir|Out-Null
$exe="$b\dunlin-protect.exe"
$review=Start-Process $exe review -PassThru
function snapshot($path){if(Test-Path -LiteralPath $path){$f=[IO.File]::Open($path,'Open','Read',([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete));try{return [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($f))}finally{$f.Dispose()}};return 'absent'}
function reply($leaf,$yes){
 $stop=[datetime]::Now.AddSeconds(6)
 $cond=New-Object Windows.Automation.PropertyCondition([Windows.Automation.AutomationElement]::ProcessIdProperty,$review.Id)
 do{$win=[Windows.Automation.AutomationElement]::RootElement.FindAll([Windows.Automation.TreeScope]::Children,$cond)|Where-Object {$_.Current.Name -eq 'Dunlin File Protection'}|Select-Object -First 1
 if(!$win){Start-Sleep -Milliseconds 100}}while(!$win -and [datetime]::Now -lt $stop)
 if(!$win){throw 'no dialog'}
 $text=($win.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)|ForEach-Object {$_.Current.Name}) -join ' '
 if(!$text.Contains($leaf.Substring(2)) -or !$text.Contains('Risk:')){throw "wrong dialog $text"}
 $id=if($yes){6}else{7}
 [void][UI]::PostMessage([IntPtr]$win.Current.NativeWindowHandle,273,[IntPtr]$id,[IntPtr]::Zero)
 Write-Output "DIALOG yes=$yes $text"
}
try{
foreach($case in @('notepad','cmd')){
 try{
 $p="$dir\$case-$([guid]::NewGuid().ToString('N')).txt";$src="$dir\$case-new.txt";[IO.File]::WriteAllText($p,'original');[IO.File]::WriteAllText($src,'replacement')
 $old=snapshot $p;$new=snapshot $src
 if($case -eq 'held'){
 $ready="$dir\open";$go="$dir\go"
 $job=Start-Job -ArgumentList $p,$ready,$go -ScriptBlock {param($p,$r,$g);$f=[IO.File]::Open($p,'Open','Write','ReadWrite');[IO.File]::WriteAllText($r,'1');while(!(Test-Path $g)){Start-Sleep -Milliseconds 50};try{$f.WriteByte(65);$f.Flush()}finally{$f.Dispose()}}
 $end=[datetime]::Now.AddSeconds(8);while(!(Test-Path $ready)){if([datetime]::Now -gt $end){throw 'open timeout'};Start-Sleep -Milliseconds 100}
 }
 & $exe mark $p;if($LASTEXITCODE){throw 'mark failed'}
 switch($case){
 'held'{[IO.File]::WriteAllText($go,'1')}
 'rename'{$job=Start-Job -ArgumentList $src,$p -ScriptBlock {param($s,$p);Add-Type 'using System.Runtime.InteropServices;public class M{[DllImport("kernel32.dll",CharSet=CharSet.Unicode)]public static extern bool MoveFileEx(string s,string p,uint f);}';[M]::MoveFileEx($s,$p,1)}}
 'replace'{$job=Start-Job -ArgumentList $src,$p -ScriptBlock {param($s,$p);[IO.File]::Replace($s,$p,($s+'.bak'))}}
 'cmd'{$actor=Start-Process cmd -ArgumentList "/d /c echo changed>$p" -PassThru}
 'notepad'{$actor=Start-Process notepad $p -PassThru;Start-Sleep -Seconds 2;$app=New-Object -ComObject WScript.Shell;if(!$app.AppActivate([IO.Path]::GetFileName($p))){throw 'editor activation failed'};$app.SendKeys('changed');Start-Sleep -Milliseconds 500;$app.SendKeys('^s')}
 'explorer'{$shell=New-Object -ComObject Shell.Application;Start-Process explorer "/select,`"$p`"";Start-Sleep -Seconds 2;$win=$shell.Windows()|Where-Object {$_.Document.Folder.Self.Path -eq $dir}|Select-Object -First 1;if(!$win){throw 'explorer activation failed'};$win.Document.SelectItem($win.Document.Folder.ParseName('explorer.txt'),29);[UI]::SetForegroundWindow([IntPtr]$win.HWND)|Out-Null;[Windows.Forms.SendKeys]::SendWait('{DELETE}')}
 }
 reply $p $false;Start-Sleep -Milliseconds 400
 if($case -eq 'held' -and $job.State -eq 'Running'){reply $p $false;Wait-Job $job -Timeout 3|Out-Null}
 Start-Sleep -Milliseconds 500
 if((snapshot $p) -ne $old -or (snapshot $src) -ne $new){throw 'denial changed path or bytes'}
 Write-Output "PASS deny $case $p sha256=$old source=$new"
 if($case -eq 'cmd'){
  foreach($yes in @($true,$false)){
   $hash=snapshot $p
   $actor=Start-Process cmd -ArgumentList "/d /c echo again>$p" -PassThru
   reply $p $yes
   if($yes){reply $p $true}
   if(!$actor.WaitForExit(4000)){throw 'actor did not finish'}
   if(((snapshot $p) -eq $hash) -eq $yes){throw 'unexpected content'}
   Write-Output "PASS cmd fresh decision $yes"
  }
 }
 }catch{Write-Output "FAIL $case $_"}
}
}finally{if(!$review.HasExited){$review.Kill()}}
