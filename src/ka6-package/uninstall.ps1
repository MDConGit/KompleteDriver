#Requires -RunAsAdministrator
# Removes everything install.ps1 added, the oldest driver first so that Windows does not fall back to an older one. Windows then goes back to the best other driver it has for the device.
$ErrorActionPreference='Stop'
$app=Join-Path $env:ProgramFiles 'KompleteDriver'
# An open panel can keep the old files in use.
Remove-ItemProperty HKCU:\Software\Microsoft\Windows\CurrentVersion\Run Ka6LowDelay -ErrorAction SilentlyContinue
Get-Process Ka6Panel -ErrorAction SilentlyContinue | Where-Object Path -eq "$app\Ka6Panel.exe" | Stop-Process
# Windows' own processing on the inputs goes back on.
if(Test-Path "$app\Ka6Panel.exe"){ Start-Process "$app\Ka6Panel.exe" -ArgumentList '/inputprocessing','on' -Wait }
if(Test-Path "$app\Ka6Asio.dll"){ Start-Process "$env:SystemRoot\System32\regsvr32.exe" -ArgumentList '/s','/u',"`"$app\Ka6Asio.dll`"" -Wait }
Get-WindowsDriver -Online | Where-Object { (Split-Path $_.OriginalFileName -Leaf) -eq 'ka6audio.inf' } | Sort-Object { [version]$_.Version } | ForEach-Object { pnputil.exe /delete-driver $_.Driver /uninstall }
Remove-Item "$env:ProgramData\Microsoft\Windows\Start Menu\Programs\Komplete Audio 6 control panel.lnk" -ErrorAction SilentlyContinue
$id='{E3B0B6F4-58C1-4C0E-9C57-2B1F0D6A6C31}'
Remove-Item "HKLM:\SOFTWARE\Microsoft\Windows\CurrentVersion\Explorer\ControlPanel\NameSpace\$id","HKLM:\SOFTWARE\Classes\CLSID\$id" -Recurse -ErrorAction SilentlyContinue
foreach($f in 'Ka6Asio.dll','Ka6Panel.exe'){ Remove-Item "$app\$f" -ErrorAction SilentlyContinue }
if((Test-Path $app) -and -not (Get-ChildItem $app)){ Remove-Item $app }
'Removed.'
