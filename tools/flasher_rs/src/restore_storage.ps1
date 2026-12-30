$ErrorActionPreference = 'Stop'
$devices = @(Get-PnpDevice -PresentOnly | Where-Object { $_.InstanceId -match '^USB\\VID_054C&PID_0D95\\' })
if ($devices.Count -ne 1) { exit 11 }
$id = $devices[0].InstanceId
if ($id -ne $expectedId) { exit 12 }
$service = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Service).Data
$inf = (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_DriverInfPath).Data
if ($service -ne 'WinUSB' -or $inf -notmatch '^oem[0-9]+\.inf$') { exit 13 }
# Include disconnected instances. Abort on missing inventory or any shared binding.
$owners = @(Get-CimInstance Win32_PnPSignedDriver | Where-Object { $_.InfName -eq $inf })
if ($owners.Count -ne 1 -or $owners[0].DeviceID -ne $id) { exit 14 }
$pnp = Join-Path $env:SystemRoot 'System32\pnputil.exe'
& $pnp /delete-driver $inf /uninstall
if ($LASTEXITCODE -ne 0) { exit 15 }
& $pnp /scan-devices
if ($LASTEXITCODE -ne 0) { exit 16 }
for ($i = 0; $i -lt 10; $i++) {
    Start-Sleep -Milliseconds 500
    $device = Get-PnpDevice -PresentOnly -InstanceId $id -ErrorAction SilentlyContinue
    if ($device.Status -eq 'OK' -and (Get-PnpDeviceProperty -InstanceId $id -KeyName DEVPKEY_Device_Service).Data -eq 'USBSTOR') { exit 0 }
}
exit 17
