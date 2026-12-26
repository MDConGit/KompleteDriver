#Requires -RunAsAdministrator
# Installs the Komplete Audio 6 driver, its ASIO driver and the control panel. Windows must already accept the driver's signature.
$ErrorActionPreference='Stop'
$app=Join-Path $env:ProgramFiles 'KompleteDriver'
# An open panel can keep the old files in use.
Get-Process Ka6Panel -ErrorAction SilentlyContinue | Where-Object Path -eq "$app\Ka6Panel.exe" | Stop-Process
pnputil.exe /add-driver (Join-Path $PSScriptRoot 'driver\Ka6Audio.inf') /install
if($LASTEXITCODE -notin 0,259,3010){ throw "The driver could not be installed (pnputil $LASTEXITCODE)." }
$restart=$LASTEXITCODE -eq 3010
New-Item -ItemType Directory -Force $app | Out-Null
Copy-Item (Join-Path $PSScriptRoot 'app\*') $app -Force
$r=Start-Process "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList '/s',"`"$app\Ka6Asio.dll`"" -Wait -PassThru
if($r.ExitCode){ throw "The ASIO driver could not be registered (regsvr32 $($r.ExitCode))." }
$link=(New-Object -ComObject WScript.Shell).CreateShortcut("$env:ProgramData\Microsoft\Windows\Start Menu\Programs\Komplete Audio 6 control panel.lnk")
$link.TargetPath="$app\Ka6Panel.exe"; $link.Save()
# An entry in the Windows Control Panel, under Hardware and Sound.
$id='{E3B0B6F4-58C1-4C0E-9C57-2B1F0D6A6C31}'; $class="HKLM:\SOFTWARE\Classes\CLSID\$id"
New-Item "$class\DefaultIcon","$class\Shell\Open\Command" -Force | Out-Null
Set-Item $class 'Komplete Audio 6'
Set-ItemProperty $class 'InfoTip' 'Sample rate, delay and monitoring of the Komplete Audio 6 (KompleteDriver)'
Set-ItemProperty $class 'System.ApplicationName' 'KompleteDriver.ControlPanel'
Set-ItemProperty $class 'System.ControlPanel.Category' '2'
Set-Item "$class\DefaultIcon" "$app\Ka6Panel.exe,0"
Set-Item "$class\Shell\Open\Command" "`"$app\Ka6Panel.exe`""
New-Item "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\ControlPanel\NameSpace\$id" -Force | Out-Null
if($restart){ 'Installed. Restart Windows to finish.' } else { 'Installed.' }
