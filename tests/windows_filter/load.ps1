$ErrorActionPreference='Stop'
$n='DunlinFixture'
sc.exe create $n type= filesys start= demand binPath= '\??\C:\DunlinFilterBuild\DunlinFixture.sys' group= 'FSFilter Activity Monitor' depend= FltMgr
foreach($key in @("HKLM:\SYSTEM\CurrentControlSet\Services\$n\Instances","HKLM:\SYSTEM\CurrentControlSet\Services\$n\Parameters\Instances")){
 New-Item "$key\Fixture" -Force | Out-Null
 New-ItemProperty $key DefaultInstance -Value Fixture -Force | Out-Null
 New-ItemProperty "$key\Fixture" Altitude -Value '370031' -Force | Out-Null
 New-ItemProperty "$key\Fixture" Flags -PropertyType DWord -Value 0 -Force | Out-Null
}
fltmc load $n
if($LASTEXITCODE){exit 1}
fltmc instances -f $n
