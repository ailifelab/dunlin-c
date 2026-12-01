$ErrorActionPreference='Stop'
$p='R:\map-'+[guid]::NewGuid().ToString('N')+'.txt'
[IO.File]::WriteAllText($p,'harmless')
$m=[IO.MemoryMappedFiles.MemoryMappedFile]::CreateFromFile($p,[IO.FileMode]::Open,([guid]::NewGuid().ToString()),0,[IO.MemoryMappedFiles.MemoryMappedFileAccess]::ReadWrite)
$v=$m.CreateViewAccessor()
try{& C:\DunlinProductBuild\dunlin-protect.exe mark $p;if(!$LASTEXITCODE){throw 'accepted active mapping'}}finally{$v.Dispose();$m.Dispose()}
& C:\DunlinProductBuild\dunlin-protect.exe mark $p;if($LASTEXITCODE){throw 'retry failed'}
Write-Host "PASS active mapping rejected; mark succeeds after close: $p"
