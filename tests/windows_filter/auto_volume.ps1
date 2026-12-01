param([Parameter(Mandatory)][string]$Original,[Parameter(Mandatory)][string]$Alias)
$ErrorActionPreference='Stop'
Add-Type -AssemblyName UIAutomationClient,UIAutomationTypes,System.Windows.Forms
Add-Type 'using System;using System.Runtime.InteropServices;public class UI{[DllImport("user32.dll",CharSet=CharSet.Unicode)]public static extern IntPtr FindWindow(string cls,string title);[DllImport("user32.dll",CharSet=CharSet.Unicode)]public static extern int GetDlgItemText(IntPtr w,int id,System.Text.StringBuilder text,int cap);[DllImport("user32.dll")]public static extern bool PostMessage(IntPtr w,uint m,IntPtr wp,IntPtr lp);[DllImport("user32.dll")]public static extern bool SetForegroundWindow(IntPtr w);}'
$b='C:\DunlinProductBuild'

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
 foreach($allow in @($true,$false)){
  $before=snapshot $Original
  if($before -eq 'absent' -or (snapshot $Alias) -ne $before){throw 'missing original or alias'}
  $value=[guid]::NewGuid().ToString('N')
  $actor=Start-Process cmd -ArgumentList "/d /c echo $value>$Alias" -PassThru
  $seen=0
  do{
   if(!(reply $Alias $allow)){throw 'expected another file review'}
   $seen++
   if($seen -gt 4){throw 'repeated request did not finish'}
  }while(!$actor.WaitForExit(500))
  $after=snapshot $Original
  if((snapshot $Alias) -ne $after -or $after -eq 'absent'){throw 'paths or bytes diverged'}
  if($allow){
   if($actor.ExitCode -or [IO.File]::ReadAllText($Original).Trim() -ne $value){throw 'write not applied'}
  }elseif(!$actor.ExitCode -or $before -ne $after){throw 'denial did not preserve file'}
  Write-Host "PASS $([datetime]::UtcNow.ToString('o')) allow=$allow reviews=$seen original=$Original alias=$Alias before=$before after=$after"
 }
}finally{if(!$review.HasExited){$review.Kill()}}
