<#
.SYNOPSIS
    安装 / 卸载 hunterMini 自定义 USB CDC 串口驱动。

.DESCRIPTION
    安装流程:
      1. 检查管理员权限, 检查设备是否在线
      2. 检查测试签名状态 (必要时加 -EnableTestSigning)
      3. 生成/复用自签名代码签名证书, 导入 受信任的根证书颁发机构 + 受信任的发布者
      4. Inf2Cat 生成 nts_daq_cdc.cat, signtool 签名
      5. pnputil 添加驱动包并绑定到 USB\VID_0483&PID_5741
    卸载流程:
      删除本 INF 对应的 oemXX.inf 驱动包并重新扫描设备, 恢复系统默认 usbser 绑定。

.PARAMETER Uninstall
    卸载驱动包, 设备恢复为 "USB 串行设备"。

.PARAMETER EnableTestSigning
    自动执行 bcdedit /set testsigning on (需重启生效)。
    Secure Boot 开启时该命令会失败, 需先在 BIOS 关闭 Secure Boot,
    或改用 高级启动 -> 启动设置 -> F7 禁用驱动程序强制签名 做临时测试。

.PARAMETER RenameOnly
    不改驱动, 只给当前设备实例写注册表 FriendlyName = hunterMini (COMx)。
    适用于保留系统默认 usbser 或 ST 官方驱动的场景, 无需签名, Secure Boot 开启也可用。

.PARAMETER RestoreName
    删除 FriendlyName, 恢复设备默认显示名称。

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\install.ps1 -EnableTestSigning

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File .\install.ps1 -Uninstall
#>
[CmdletBinding()]
param(
    [switch]$Uninstall,
    [switch]$EnableTestSigning,
    [switch]$RenameOnly,
    [switch]$RestoreName
)

$ErrorActionPreference = 'Stop'

$Here         = Split-Path -Parent $MyInvocation.MyCommand.Definition
$InfPath      = Join-Path $Here 'nts_daq_cdc.inf'
$CatPath      = Join-Path $Here 'nts_daq_cdc.cat'
$CertSubject  = 'CN=ALIENTEK-NTS Test Driver'
$HwidPattern  = 'USB\VID_0483&PID_5741*'
$ExpectedName = 'hunterMini'

function Assert-Admin {
    $principal = New-Object Security.Principal.WindowsPrincipal([Security.Principal.WindowsIdentity]::GetCurrent())
    if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        throw '需要管理员权限, 请以管理员身份运行 PowerShell 后重试。'
    }
}

function Find-Tool {
    param([string]$Name, [string]$Arch = 'x64')

    $cmd = Get-Command $Name -ErrorAction SilentlyContinue
    if ($cmd) { return $cmd.Source }

    $roots = @(
        "${env:ProgramFiles(x86)}\Windows Kits\10\bin",
        "$env:ProgramFiles\Windows Kits\10\bin",
        "${env:ProgramFiles(x86)}\Windows Kits\10\App Certification Kit"
    )
    $found = @()
    foreach ($root in $roots) {
        if (Test-Path $root) {
            $found += Get-ChildItem $root -Recurse -Filter $Name -ErrorAction SilentlyContinue
        }
    }
    if ($found.Count -eq 0) { return $null }

    $pick = $found | Where-Object { $_.FullName -match "\\$Arch\\" } |
            Sort-Object FullName -Descending | Select-Object -First 1
    if (-not $pick) { $pick = $found | Sort-Object FullName -Descending | Select-Object -First 1 }
    return $pick.FullName
}

function Get-TargetDevice {
    Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
        Where-Object { $_.InstanceId -like $HwidPattern }
}

function Get-OurPublishedInf {
    $current = $null
    $result  = @()
    foreach ($line in (& pnputil.exe /enum-drivers)) {
        if ($line -match '(oem\d+\.inf)') { $current = $Matches[1] }
        if ($line -match 'nts_daq_cdc\.inf' -and $current) { $result += $current }
    }
    return ($result | Select-Object -Unique)
}

function Uninstall-Driver {
    Assert-Admin

    $targets = Get-OurPublishedInf
    if ($targets.Count -eq 0) {
        Write-Host '未发现已安装的 nts_daq_cdc.inf 驱动包。' -ForegroundColor Yellow
    }
    foreach ($oem in $targets) {
        Write-Host "删除驱动包 $oem ..." -ForegroundColor Cyan
        & pnputil.exe /delete-driver $oem /uninstall /force
    }

    try { & pnputil.exe /scan-devices | Out-Null } catch { }
    Start-Sleep -Seconds 2

    foreach ($storeName in @('Root', 'TrustedPublisher', 'My')) {
        $store = New-Object System.Security.Cryptography.X509Certificates.X509Store($storeName, 'LocalMachine')
        $store.Open('ReadWrite')
        foreach ($c in @($store.Certificates | Where-Object { $_.Subject -eq $CertSubject })) {
            $store.Remove($c)
        }
        $store.Close()
    }

    $dev = Get-TargetDevice
    if ($dev) {
        $dev | Select-Object Status, FriendlyName, InstanceId | Format-List
    }
    Write-Host '卸载完成, 设备已恢复为系统默认的 "USB 串行设备"。' -ForegroundColor Green
}

function Install-Driver {
    Assert-Admin

    if (-not (Test-Path $InfPath)) { throw "找不到 INF: $InfPath" }

    $device = Get-TargetDevice
    if (-not $device) {
        Write-Warning "当前未检测到 $HwidPattern 设备, 请先插入设备。驱动包仍会被添加。"
    } else {
        Write-Host ("检测到设备: {0} ({1})" -f $device.FriendlyName, $device.InstanceId) -ForegroundColor Cyan
        Write-Host '重新安装驱动后 COM 口号可能变化。'
    }

    # 测试签名状态
    $testSigningOn = $false
    try {
        $bcd = (& bcdedit.exe /enum '{current}' 2>&1 | Out-String)
        $testSigningOn = ($bcd -match 'testsigning\s+(Yes|On)')
    } catch { }

    if (-not $testSigningOn) {
        if ($EnableTestSigning) {
            Write-Host '正在开启测试签名 ...' -ForegroundColor Cyan
            & bcdedit.exe /set testsigning on | Out-Host
            if ($LASTEXITCODE -ne 0) {
                throw '开启测试签名失败(通常因 Secure Boot 已启用)。请在 BIOS 关闭 Secure Boot 后重试, 或使用 高级启动 -> 启动设置 -> F7 禁用驱动程序强制签名。'
            }
            Write-Warning '测试签名已开启, 请重启后重新运行本脚本。'
            return
        }
        Write-Warning '系统未开启测试签名, 自签名驱动可能被拒绝安装。建议加 -EnableTestSigning 参数 (需 BIOS 关闭 Secure Boot)。'
    }

    # 自签名证书
    $cert = Get-ChildItem Cert:\LocalMachine\My |
            Where-Object { $_.Subject -eq $CertSubject -and $_.NotAfter -gt (Get-Date) } |
            Sort-Object NotAfter -Descending | Select-Object -First 1

    if (-not $cert) {
        Write-Host '创建自签名代码签名证书 ...' -ForegroundColor Cyan
        $cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject $CertSubject `
                    -KeyAlgorithm RSA -KeyLength 2048 -HashAlgorithm SHA256 `
                    -KeyExportPolicy Exportable -CertStoreLocation 'Cert:\LocalMachine\My'
    }
    Write-Host "使用证书: $($cert.Thumbprint)" -ForegroundColor Cyan

    foreach ($storeName in @('Root', 'TrustedPublisher')) {
        $store = New-Object System.Security.Cryptography.X509Certificates.X509Store($storeName, 'LocalMachine')
        $store.Open('ReadWrite')
        $store.Add($cert)
        $store.Close()
    }

    # 生成并签名目录文件
    if (Test-Path $CatPath) { Remove-Item $CatPath -Force }

    $inf2cat = Find-Tool -Name 'Inf2Cat.exe' -Arch 'x64'
    if (-not $inf2cat) { throw '未找到 Inf2Cat.exe, 请安装 Windows SDK / WDK。' }
    Write-Host "Inf2Cat: $inf2cat" -ForegroundColor DarkGray
    & $inf2cat /driver:$Here /os:10_X64,10_VB_ARM64
    if (-not (Test-Path $CatPath)) { throw '生成 nts_daq_cdc.cat 失败, 请检查 Inf2Cat 输出。' }

    $signtool = Find-Tool -Name 'signtool.exe' -Arch 'x64'
    if (-not $signtool) { throw '未找到 signtool.exe, 请安装 Windows SDK 的 Signing Tools 组件。' }
    Write-Host "signtool: $signtool" -ForegroundColor DarkGray
    & $signtool sign /v /sm /s My /n $CertSubject /fd SHA256 $CatPath
    if ($LASTEXITCODE -ne 0) { throw '目录文件签名失败。' }

    # 添加驱动包并安装到匹配设备
    Write-Host '添加驱动包并安装到匹配设备 ...' -ForegroundColor Cyan
    & pnputil.exe /add-driver $InfPath /install
    if ($LASTEXITCODE -ne 0) { throw 'pnputil 添加驱动失败, 请查看上方输出。' }

    try { & pnputil.exe /scan-devices | Out-Null } catch { }
    Start-Sleep -Seconds 3

    $device = Get-TargetDevice
    if ($device) {
        $device | Select-Object Status, FriendlyName, InstanceId | Format-List
        if ($device.FriendlyName -like "$ExpectedName*") {
            Write-Host "安装成功, 设备名称: $($device.FriendlyName)" -ForegroundColor Green
        } else {
            Write-Warning "驱动包已安装, 但名称仍为 $($device.FriendlyName)。请拔插设备, 或在设备管理器中 更新驱动程序 -> 浏览我的电脑 -> 让我从可用列表中选择 -> $ExpectedName。"
        }
    } else {
        Write-Warning '设备当前不在线, 驱动包已添加, 插入后自动绑定。'
    }
}

function Get-DeviceInstancePath {
    $dev = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue |
           Where-Object { $_.InstanceId -like $HwidPattern } | Select-Object -First 1
    if ($dev) { return $dev.InstanceId }
    return $null
}

function Get-DevicePortName {
    param([string]$InstanceId)

    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Default)
    $key = $base.OpenSubKey('SYSTEM\CurrentControlSet\Enum\' + $InstanceId + '\Device Parameters')
    if ($key) {
        $portName = $key.GetValue('PortName')
        $key.Close()
        if ($portName) { return $portName }
    }

    $com = Get-CimInstance Win32_SerialPort -ErrorAction SilentlyContinue |
           Where-Object { $_.PNPDeviceID -eq $InstanceId } | Select-Object -First 1
    if ($com) { return $com.DeviceID }
    return $null
}

function Set-DeviceFriendlyName {
    param([string]$InstanceId, [string]$Name)

    $subKey = 'SYSTEM\CurrentControlSet\Enum\' + $InstanceId
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Default)

    # Enum 键归 SYSTEM 所有, 先取得所有权
    $key = $base.OpenSubKey($subKey, [Microsoft.Win32.RegistryKeyPermissionCheck]::ReadWriteSubTree, [System.Security.AccessControl.RegistryRights]::TakeOwnership)
    if (-not $key) { throw "打不开注册表键: $subKey" }
    $acl = $key.GetAccessControl([System.Security.AccessControl.AccessControlSections]::None)
    $acl.SetOwner((New-Object System.Security.Principal.NTAccount('BUILTIN\Administrators')))
    $key.SetAccessControl($acl)
    $key.Close()

    # 授予 Administrators 完全控制
    $key = $base.OpenSubKey($subKey, [Microsoft.Win32.RegistryKeyPermissionCheck]::ReadWriteSubTree, [System.Security.AccessControl.RegistryRights]::ChangePermissions)
    $acl = $key.GetAccessControl()
    $rule = New-Object System.Security.AccessControl.RegistryAccessRule('BUILTIN\Administrators', 'FullControl', 'ContainerInherit,ObjectInherit', 'None', 'Allow')
    $acl.AddAccessRule($rule)
    $key.SetAccessControl($acl)
    $key.Close()

    # 写入或删除 FriendlyName
    $key = $base.OpenSubKey($subKey, $true)
    if ($Name) {
        $key.SetValue('FriendlyName', $Name, [Microsoft.Win32.RegistryValueKind]::String)
    } else {
        $key.DeleteValue('FriendlyName', $false)
    }
    $key.Close()
}

function Rename-Device {
    Assert-Admin

    $instance = Get-DeviceInstancePath
    if (-not $instance) { throw "未找到设备 $HwidPattern, 请先插入设备。" }

    $portName = Get-DevicePortName -InstanceId $instance
    $newName = $ExpectedName
    if ($portName) { $newName = "$ExpectedName ($portName)" }

    Set-DeviceFriendlyName -InstanceId $instance -Name $newName
    Write-Host "已写入 FriendlyName = $newName" -ForegroundColor Cyan

    & pnputil.exe /restart-device "$instance" 2>&1 | Out-Host
    Start-Sleep -Seconds 2

    $dev = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -eq $instance }
    if ($dev) { $dev | Select-Object Status, FriendlyName, InstanceId | Format-List }
    Write-Host '修改完成。若设备管理器未刷新, 拔插一次 USB 或按 F5 刷新即可。' -ForegroundColor Green
}

function Restore-Device {
    Assert-Admin

    $instance = Get-DeviceInstancePath
    if (-not $instance) { throw "未找到设备 $HwidPattern, 请先插入设备。" }

    # 恢复成系统默认的 "<设备描述> (COMx)"。
    # 注意: 直接删除 FriendlyName 会连 "(COMx)" 后缀一起丢掉,
    # 因为该后缀是安装时由 Windows 生成并写入 FriendlyName 的。
    $desc = $null
    $base = [Microsoft.Win32.RegistryKey]::OpenBaseKey([Microsoft.Win32.RegistryHive]::LocalMachine, [Microsoft.Win32.RegistryView]::Default)
    $key = $base.OpenSubKey('SYSTEM\CurrentControlSet\Enum\' + $instance)
    if ($key) {
        $raw = [string]$key.GetValue('DeviceDesc')
        $key.Close()
        if ($raw -like '*;*') { $desc = $raw.Substring($raw.LastIndexOf(';') + 1) }
    }
    if (-not $desc) { $desc = 'USB Serial Device' }

    $portName = Get-DevicePortName -InstanceId $instance
    if ($portName) {
        Set-DeviceFriendlyName -InstanceId $instance -Name "$desc ($portName)"
        Write-Host "已恢复显示名称: $desc ($portName)" -ForegroundColor Cyan
    } else {
        Set-DeviceFriendlyName -InstanceId $instance -Name $null
        Write-Host '已删除 FriendlyName' -ForegroundColor Cyan
    }

    & pnputil.exe /restart-device "$instance" 2>&1 | Out-Host
    Start-Sleep -Seconds 2

    $dev = Get-PnpDevice -PresentOnly -ErrorAction SilentlyContinue | Where-Object { $_.InstanceId -eq $instance }
    if ($dev) { $dev | Select-Object Status, FriendlyName, InstanceId | Format-List }
    Write-Host '已恢复默认显示名称。' -ForegroundColor Green
}

if ($RestoreName) { Restore-Device }
elseif ($RenameOnly) { Rename-Device }
elseif ($Uninstall) { Uninstall-Driver }
else { Install-Driver }
