param(
    [string]$CertPfx      = $env:MALI_TEST_CERT_PFX,
    [string]$CertPassword = $env:MALI_TEST_CERT_PASS
)
if (-not $CertPassword) { throw "Set -CertPassword or MALI_TEST_CERT_PASS." }
$ErrorActionPreference = 'Stop'
$Ver      = '29.0.146.62'
$BasePkg  = 'E:\driver_from_D\Build\ExperimentalD3D\StagedNativeDirectPackage\StageA_DirectNative_GL_GLES_CL'
$OutPkg   = 'E:\driver_from_D\Build\ExperimentalD3D\StagedNativeDirectPackage\StageA_HLK_29_0_146_62'
$KmdSys   = "E:\driver_from_D\Build\KmdTimestampExp\$Ver\MaliWddm.sys"
$UmdArm64 = 'E:\driver_from_D\MT6789__WINDRIVER\windrv\mesa\build\d3d10umd-hlk-arm64\RennsProject_arm_mali_umd.dll'
$VerRes   = 'E:\driver_from_D\MT6789__WINDRIVER\windrv\mesa\build\d3d10umd-hlk-arm64\MaliWddmUmdVersion.res'
if (-not $CertPfx -or -not (Test-Path $CertPfx)) { throw "Set -CertPfx or MALI_TEST_CERT_PFX to a local test-signing PFX." }
$SignTool = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\signtool.exe'
$Inf2Cat  = 'E:\driver_from_D\MT6789__WINDRIVER\external\wdk\bin\10.0.26100.0\x86\Inf2Cat.exe'

if (Test-Path $OutPkg) { Remove-Item -Recurse -Force $OutPkg }
New-Item -ItemType Directory -Force -Path $OutPkg | Out-Null

Get-ChildItem $BasePkg | Where-Object { $_.Extension -notin @('.cat', '.inf') } | ForEach-Object {
    Copy-Item -Force $_.FullName (Join-Path $OutPkg $_.Name)
}
Copy-Item -Force $KmdSys   (Join-Path $OutPkg 'RennsProject_arm_mali.sys')
Copy-Item -Force $UmdArm64 (Join-Path $OutPkg 'RennsProject_arm_mali_umd.dll')

# Verify zero GL46 leakage in staged ARM64 D3D10/11/9 UMD
$umdAscii = [Text.Encoding]::ASCII.GetString([IO.File]::ReadAllBytes((Join-Path $OutPkg 'RennsProject_arm_mali_umd.dll')))
if ($umdAscii.Contains('PANFROST_EXP_GL46')) {
    throw "ABORT: staged RennsProject_arm_mali_umd.dll contains PANFROST_EXP_GL46!"
}

Add-Type -TypeDefinition @"
using System;
using System.IO;
using System.Runtime.InteropServices;
public static class VerStamp62 {
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern IntPtr BeginUpdateResourceW(string pFileName, bool bDeleteExistingResources);
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    static extern bool UpdateResourceW(IntPtr hUpdate, IntPtr lpType, IntPtr lpName, ushort wLanguage, byte[] lpData, uint cbData);
    [DllImport("kernel32.dll", SetLastError = true)]
    static extern bool EndUpdateResourceW(IntPtr hUpdate, bool fDiscard);
    public static byte[] Extract(string resPath) {
        byte[] raw = File.ReadAllBytes(resPath);
        int off = 32;
        uint dataSize = BitConverter.ToUInt32(raw, off);
        uint hdrSize  = BitConverter.ToUInt32(raw, off + 4);
        byte[] payload = new byte[dataSize];
        Array.Copy(raw, off + (int)hdrSize, payload, 0, (int)dataSize);
        return payload;
    }
    public static void Stamp(string pePath, byte[] verPayload) {
        IntPtr h = BeginUpdateResourceW(pePath, false);
        if (h == IntPtr.Zero) throw new Exception("BeginUpdateResourceW failed: " + Marshal.GetLastWin32Error());
        if (!UpdateResourceW(h, (IntPtr)16, (IntPtr)1, 0x0409, verPayload, (uint)verPayload.Length)) {
            int e = Marshal.GetLastWin32Error(); EndUpdateResourceW(h, true);
            throw new Exception("UpdateResourceW failed: " + e);
        }
        if (!EndUpdateResourceW(h, false)) throw new Exception("EndUpdateResourceW failed: " + Marshal.GetLastWin32Error());
    }
}
"@
$verPayload = [VerStamp62]::Extract($VerRes)
foreach ($umdOther in @('RennsProject_arm_mali_umd_x64.dll', 'RennsProject_arm_mali_umd_wow.dll')) {
    $p = Join-Path $OutPkg $umdOther
    & $SignTool remove /s $p 2>$null | Out-Null
    [VerStamp62]::Stamp($p, $verPayload)
    $fv = (Get-Item $p).VersionInfo.FileVersion
    if ($fv -ne $Ver) { throw "Stamp mismatch on $umdOther ($fv)" }
}

$infContent = (Get-Content -Raw (Join-Path $BasePkg 'RennsProject_arm_mali_direct_gl_cl.inf'))
$infContent = $infContent -replace 'DriverVer\s*=\s*[^\r\n]+', "DriverVer   = 12/28/2026,$Ver"
$infContent = $infContent -replace '(\[MaliWddm_Install\.NT\]\r?\n)', "`$1FeatureScore = D1`r`n"
$infPath = Join-Path $OutPkg 'RennsProject_arm_mali_direct_gl_cl.inf'
[System.IO.File]::WriteAllText($infPath, $infContent, [System.Text.Encoding]::ASCII)

foreach ($f in @('RennsProject_arm_mali.sys', 'RennsProject_arm_mali_umd.dll', 'RennsProject_arm_mali_umd_x64.dll', 'RennsProject_arm_mali_umd_wow.dll')) {
    & $SignTool sign /fd SHA256 /f $CertPfx /p $CertPassword (Join-Path $OutPkg $f) | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "signtool failed on $f" }
}
& $Inf2Cat "/driver:$OutPkg" /os:10_GE_ARM64 /verbose *> (Join-Path $OutPkg '..\inf2cat_29_0_146_62.log')
if ($LASTEXITCODE -ne 0) { throw "Inf2Cat failed!" }
& $SignTool sign /fd SHA256 /f $CertPfx /p $CertPassword (Join-Path $OutPkg 'rennsproject_arm_mali_direct_gl_cl.cat') | Out-Null
if ($LASTEXITCODE -ne 0) { throw "signtool failed on cat" }

foreach ($f in @('RennsProject_arm_mali.sys', 'RennsProject_arm_mali_umd.dll', 'RennsProject_arm_mali_umd_x64.dll', 'RennsProject_arm_mali_umd_wow.dll', 'rennsproject_arm_mali_direct_gl_cl.cat')) {
    $fp = Join-Path $OutPkg $f
    $sig = Get-AuthenticodeSignature $fp
    $fv  = (Get-Item $fp).VersionInfo.FileVersion
    $sha = (Get-FileHash $fp -Algorithm SHA256).Hash.Substring(0, 16)
    Write-Host ("  [VERIFIED] {0,-40} Ver={1,-12} Thumb={2} SHA={3}..." -f $f, ($fv -replace '^\s*$','-'), $sig.SignerCertificate.Thumbprint.Substring(0,8), $sha)
}

# Build delta zip containing only changed files vs StageA_DirectNative_GL_GLES_CL (0.2.146.58) + install/rollback scripts
$DeltaRoot = 'E:\driver_from_D\Build\ExperimentalD3D\StagedNativeDirectPackage\delta_29_0_146_62'
$DeltaChg  = Join-Path $DeltaRoot 'changed'
$DeltaZip  = 'E:\driver_from_D\Build\ExperimentalD3D\StagedNativeDirectPackage\delta_29_0_146_62.zip'
if (Test-Path $DeltaRoot) { Remove-Item -Recurse -Force $DeltaRoot }
if (Test-Path $DeltaZip)  { Remove-Item -Force $DeltaZip }
New-Item -ItemType Directory -Force -Path $DeltaChg | Out-Null

$manifest = @()
foreach ($item in (Get-ChildItem $OutPkg -File | Sort-Object Name)) {
    $shaNew = (Get-FileHash $item.FullName -Algorithm SHA256).Hash
    $manifest += "$shaNew  $($item.Name)"
    $baseFile = Join-Path $BasePkg $item.Name
    $changed = $true
    if (Test-Path $baseFile) {
        $shaBase = (Get-FileHash $baseFile -Algorithm SHA256).Hash
        if ($shaBase -eq $shaNew) { $changed = $false }
    }
    if ($changed) {
        Copy-Item -Force $item.FullName (Join-Path $DeltaChg $item.Name)
    }
}
$manifest | Set-Content -Encoding ascii (Join-Path $DeltaRoot 'MANIFEST_SHA256.txt')
Copy-Item -Force 'E:\driver_from_D\Build\ExperimentalD3D\StagedNativeDirectPackage\install_29_0_146_62_diinstall.ps1' (Join-Path $DeltaRoot 'install_29_0_146_62_diinstall.ps1')
Copy-Item -Force 'E:\driver_from_D\Build\ExperimentalD3D\StagedNativeDirectPackage\rollback_29_0_146_62.ps1' (Join-Path $DeltaRoot 'rollback_29_0_146_62.ps1')
Compress-Archive -Path "$DeltaRoot\*" -DestinationPath $DeltaZip -Force
$zfi = Get-Item $DeltaZip
Write-Host ("DELTA_ZIP={0} ({1:N0} bytes)" -f $zfi.FullName, $zfi.Length)
Write-Host "PACKAGE_READY_29_0_146_62=PASS" -ForegroundColor Green

