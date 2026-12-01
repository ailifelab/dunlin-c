$ErrorActionPreference='Stop'
$p='R:\original.txt';$alias='R:\alias.txt'
function Evidence { foreach($f in $p,$alias){if(!(Test-Path -LiteralPath $f)){throw "missing $f"};(Get-FileHash $f).Hash} }
$before=Evidence
if([IO.File]::ReadAllText($p).Trim() -ne 'original'){throw 'wrong baseline'}
try{[IO.File]::WriteAllText($alias,'unexpected');throw 'unprotected alias'}catch [UnauthorizedAccessException]{}
$control='R:\unmarked.txt'
[IO.File]::WriteAllText($control,'safe')
$t=[IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile($control,[IO.FileMode]::Open,([guid]::NewGuid().ToString()),0,[IO.MemoryMappedFiles.MemoryMappedFileAccess]::ReadWrite)
$t.Dispose()
$m=$null
try{$m=[IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile($alias,[IO.FileMode]::Open,([guid]::NewGuid().ToString()),0,[IO.MemoryMappedFiles.MemoryMappedFileAccess]::ReadWrite)}catch{Write-Output "mapping rejected: $_"}
if($m){$m.Dispose();throw 'writable mapping accepted'}
$after=Evidence
if(Compare-Object $before $after){throw 'path or content changed'}
Write-Output "PASS alias and mapping refused: $alias and $p SHA256=$($after[0])"
