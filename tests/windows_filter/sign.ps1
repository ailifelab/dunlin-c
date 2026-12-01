$ErrorActionPreference='Stop'
$cert=Get-Item Cert:\CurrentUser\My\6A6AC410F4423DE155F02AC0E6BF47E8768C6FBE
$sig=Get-ChildItem 'C:\Program Files (x86)\Windows Kits\10\bin\*\arm64\signtool.exe'|Select-Object -Last 1
& $sig.FullName sign /fd SHA256 /sha1 $cert.Thumbprint C:\DunlinFilterBuild\DunlinFixture.sys
exit $LASTEXITCODE
