$ErrorActionPreference='Stop'
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes,System.Windows.Forms
Add-Type 'using System;using System.Runtime.InteropServices;public class UI{[DllImport("user32.dll",CharSet=CharSet.Unicode)]public static extern IntPtr FindWindow(string cls,string title);[DllImport("user32.dll",CharSet=CharSet.Unicode)]public static extern int GetDlgItemText(IntPtr w,int id,System.Text.StringBuilder text,int cap);[DllImport("user32.dll")]public static extern bool PostMessage(IntPtr w,uint m,IntPtr wp,IntPtr lp);[DllImport("user32.dll")]public static extern bool SetForegroundWindow(IntPtr w);}'
$b='C:\DunlinProductBuild'
$dir=Join-Path 'R:\' ('case-'+[guid]::NewGuid().ToString('N'));mkdir $dir|Out-Null
$exe="$b\dunlin-protect.exe"
$review=Start-Process $exe review -PassThru
function snapshot($path){if(Test-Path -LiteralPath $path){$f=[IO.File]::Open($path,'Open','Read',([IO.FileShare]::ReadWrite -bor [IO.FileShare]::Delete));try{return [BitConverter]::ToString([Security.Cryptography.SHA256]::Create().ComputeHash($f))}finally{$f.Dispose()}};return 'absent'}
function reply($leaf,$yes){
 $stop=[datetime]::Now.AddSeconds(7)
 do{$hw=[UI]::FindWindow('#32770','Dunlin File Protection')
 if($hw -eq [IntPtr]::Zero){Start-Sleep -Milliseconds 80}}while($hw -eq [IntPtr]::Zero -and [datetime]::Now -lt $stop)
 if($hw -eq [IntPtr]::Zero){return}
 $buf=New-Object Text.StringBuilder 4096
 [void][UI]::GetDlgItemText($hw,65535,$buf,$buf.Capacity)
 $text=$buf.ToString()
 if(!$text.Contains('Risk:')){
  $el=[Windows.Automation.AutomationElement]::FromHandle($hw)
  $text=($el.FindAll([Windows.Automation.TreeScope]::Descendants,[Windows.Automation.Condition]::TrueCondition)|ForEach-Object {$_.Current.Name}) -join ' '
 }
 if(!$text.Contains($leaf.Substring(2)) -or !$text.Contains('Risk:')){throw "wrong dialog $text"}
 $id=if($yes){6}else{7}
 [void][UI]::PostMessage($hw,273,[IntPtr]$id,[IntPtr]::Zero)
 Write-Host "DIALOG yes=$yes $text"
 return $true
}
try {
foreach($case in 'cmd','script','notepad','explorer'){
 try {
 $leaf="$case-$([guid]::NewGuid().ToString('N').Substring(0,6)).txt";$p=Join-Path $dir $leaf
 [IO.File]::WriteAllText($p,'original')
 & $exe mark $p;if($LASTEXITCODE){throw 'mark failed'}
 if($case -eq 'explorer'){
  $shell=New-Object -ComObject Shell.Application
  Start-Process explorer "/select,`"$p`"";Start-Sleep -Seconds 1
  $w=$shell.Windows()|Where-Object {$_.Document.Folder.Self.Path -eq $dir}|Select-Object -First 1
  if(!$w){throw 'Explorer window unavailable'}
 }
 if($case -eq 'notepad'){Start-Process notepad $p;Start-Sleep -Seconds 2}
 foreach($allow in @($true,$false)){
  $before=snapshot $p;$actor=$null
  switch($case){
   'cmd' {$actor=Start-Process cmd -ArgumentList "/d /c echo edited-$allow>$p" -PassThru}
   'script' {$actor=Start-Process powershell -ArgumentList "-NoProfile -Command [IO.File]::WriteAllText('$p','script-$allow')" -PassThru}
   'explorer' {
    $w.Document.SelectItem($w.Document.Folder.ParseName($leaf),29)
    [void][UI]::SetForegroundWindow([IntPtr]$w.HWND);Start-Sleep -Milliseconds 250
    [Windows.Forms.SendKeys]::SendWait('{F2}');Start-Sleep -Milliseconds 300
    $visible=$w.Document.Folder.ParseName($leaf).Name
    [Windows.Forms.SendKeys]::SendWait("^a"+"next-$visible"+"{ENTER}")
   }
   'notepad' {
    $app=New-Object -ComObject WScript.Shell
    if(!$app.AppActivate($leaf)){throw 'cannot activate editor'}
    $app.SendKeys("edit$allow");Start-Sleep -Milliseconds 300
    $app.SendKeys('^s');Start-Sleep -Milliseconds 200
    $window=Get-Process notepad|Where-Object {$_.MainWindowTitle.Contains($leaf)}|Select-Object -First 1
    [void][UI]::PostMessage([IntPtr]$window.MainWindowHandle,273,[IntPtr]3,[IntPtr]::Zero)
   }
  }
  $seen=0
  for($i=0;$i -lt 10;$i++){
   if(!(reply $p $allow)){break}
   $seen++;Start-Sleep -Milliseconds 350
   if($actor -and $actor.HasExited){break}
  }
  if(!$seen){throw "missing dialog allow=$allow"}
  if($actor -and !$actor.WaitForExit(4000)){throw 'actor timeout'}
  $dest=Join-Path $dir "next-$leaf"
  if($allow -and $case -eq 'explorer'){
   if((Test-Path $p) -or (snapshot $dest) -ne $before){throw 'rename not applied'}
   $p=$dest;$leaf="next-$leaf"
  }elseif($allow){if((snapshot $p) -eq $before){throw 'allow had no effect'}}
  else{if((snapshot $p) -ne $before -or (Test-Path $dest)){throw 'denial changed path or content'}}
  Write-Output "PASS $case allow=$allow prompts=$seen path=$p sha=$(snapshot $p)"
 }
 }catch{Write-Output "FAIL $case $_"}
}
}finally{if(!$review.HasExited){$review.Kill()}}
