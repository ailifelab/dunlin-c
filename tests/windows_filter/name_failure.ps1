$ErrorActionPreference='Stop'
$p='R:\alias.txt';$expected=(Get-FileHash $p).Hash
foreach($mode in @('Open','Truncate')){
 $failed=$false
 try{
  $h=[IO.FileStream]::new($p,[IO.FileMode]::$mode,[IO.FileAccess]::Write,[IO.FileShare]::ReadWrite,1)
  try{$h.WriteByte(65);$h.Flush()}finally{$h.Dispose()}
 }catch [UnauthorizedAccessException]{$failed=$true}catch [IO.IOException]{$failed=$true}
 if(!$failed -or (Get-FileHash $p).Hash -ne $expected -or (Get-FileHash 'R:\original.txt').Hash -ne $expected){throw "changed $mode"}
 Write-Host "PASS injected name error $mode; both names intact SHA256=$expected"
}
