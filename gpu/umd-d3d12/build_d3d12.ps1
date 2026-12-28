$ErrorActionPreference = 'Stop'
$WorkRoot = 'E:\driver_from_D\Build\ExperimentalD3D\d3d12_work'
$OutDir   = 'E:\driver_from_D\Build\ExperimentalD3D\d3d12_work\out'
$WdkRoot  = 'D:\PORT\iOS 27\MT6789__WINDRIVER\external\wdk'
$SdkVer   = '10.0.26100.0'
$ClangCl  = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe'
$VcRoot   = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717'
$Linker   = Join-Path $VcRoot 'bin\Hostx64\x64\link.exe'
$SdkRoot  = 'C:\Program Files (x86)\Windows Kits\10'

$SysIncArgs = @(
    '/imsvc', (Join-Path $WdkRoot "Include\$SdkVer\um"),
    '/imsvc', (Join-Path $WdkRoot "Include\$SdkVer\shared"),
    '/imsvc', (Join-Path $SdkRoot "Include\$SdkVer\um"),
    '/imsvc', (Join-Path $SdkRoot "Include\$SdkVer\shared"),
    '/imsvc', (Join-Path $SdkRoot "Include\$SdkVer\ucrt"),
    '/imsvc', (Join-Path $VcRoot  'include')
)

$ExpRo     = 'D:\PORT\iOS 27\edk2-UEFI-mtk\FINAL_DRIVER\P13001L\MT6789\Windows\src\ARM_Mali-G57_MC2\experimental'
$BridgeInc = Join-Path $ExpRo 'gpu-bridge\include'
$BridgeSrc = Get-ChildItem (Join-Path $ExpRo 'gpu-bridge\src') -Filter '*.c' | Sort-Object Name | ForEach-Object { $_.FullName }
$ApiInc    = Join-Path $WorkRoot 'd3d12\include'
$ApiSrc    = Get-ChildItem (Join-Path $WorkRoot 'd3d12\src') -Filter '*.c' | Sort-Object Name | ForEach-Object { $_.FullName }
$DefFile   = Join-Path $WorkRoot 'd3d12\def\mali_d3d12_exp.def'

$Targets = @(
    @{ Arch = 'arm64'; Triple = 'aarch64-pc-windows-msvc'; Machine = 'ARM64' },
    @{ Arch = 'x64';   Triple = 'x86_64-pc-windows-msvc';  Machine = 'X64'   },
    @{ Arch = 'x86';   Triple = 'i686-pc-windows-msvc';    Machine = 'X86'   }
)

foreach ($t in $Targets) {
    $Arch = $t.Arch
    $ArchOut = Join-Path $OutDir $Arch
    $ObjDir  = Join-Path $ArchOut 'obj'
    New-Item -ItemType Directory -Force -Path $ObjDir | Out-Null
    $Objs = @()
    foreach ($src in ($BridgeSrc + $ApiSrc)) {
        $base = [IO.Path]::GetFileNameWithoutExtension($src)
        $obj  = Join-Path $ObjDir "$base.obj"
        $Objs += $obj
        $extra = @()
        if ($Arch -eq 'arm64') {
            $extra += '/DMALI_EXP_FREESTANDING_CRT'
            if ($base -eq 'mali_crt_shim') { $extra += '-fno-builtin' }
        }
        $cArgs = @(
            "--target=$($t.Triple)", '/nologo', '/c', '/O2', '/W4', '/WX', '/TC', '/MD', '/GS-',
            '/D_CRT_SECURE_NO_WARNINGS', '/DNOMINMAX', '/DD3D_UMD_INTERFACE_VERSION=0x5002',
            '-Wno-microsoft-anon-tag', "-I$BridgeInc", "-I$ApiInc"
        ) + $extra + $SysIncArgs + @("/Fo$obj", $src)
        & $ClangCl @cArgs
        if ($LASTEXITCODE -ne 0) { throw "Compile failed ($Arch): $src" }
    }
    $DllOut = Join-Path $ArchOut 'mali_d3d12_exp.dll'
    $Libs = if ($Arch -eq 'arm64') {
        @('kernel32.lib','gdi32.lib','advapi32.lib','ucrt.lib','ntdll.lib','clang_rt.builtins-aarch64.lib')
    } else {
        @('kernel32.lib','gdi32.lib','advapi32.lib','ucrt.lib','ntdll.lib','msvcrt.lib','vcruntime.lib')
    }
    $LFlags = if ($Arch -eq 'arm64') { @('/NODEFAULTLIB','/ENTRY:DllMain') } elseif ($Arch -eq 'x86') { @('/SAFESEH:NO') } else { @() }
    $LinkArgs = @(
        '/nologo', '/DLL', "/MACHINE:$($t.Machine)", "/DEF:$DefFile", "/OUT:$DllOut",
        "/LIBPATH:$(Join-Path $VcRoot "lib\$Arch")",
        "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\um\$Arch")",
        "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\ucrt\$Arch")"
    ) + $LFlags + $Objs + $Libs
    & $Linker @LinkArgs
    if ($LASTEXITCODE -ne 0) { throw "Link failed ($Arch)" }
    Write-Host "BUILT $Arch -> $DllOut ($((Get-Item $DllOut).Length) B)"
}

# Build & run x64 host test_d3d12_umd.exe
$TestOut = Join-Path $OutDir 'tests'
$TObjDir = Join-Path $TestOut 'obj'
New-Item -ItemType Directory -Force -Path $TObjDir | Out-Null
$TObjs = @()
foreach ($src in ($BridgeSrc + $ApiSrc + @(Join-Path $WorkRoot 'tests\test_d3d12_umd.c'))) {
    $base = [IO.Path]::GetFileNameWithoutExtension($src)
    $obj  = Join-Path $TObjDir "$base.obj"
    $TObjs += $obj
    $cArgs = @(
        '--target=x86_64-pc-windows-msvc', '/nologo', '/c', '/O2', '/W4', '/WX', '/TC', '/MD',
        '/D_CRT_SECURE_NO_WARNINGS', '/DNOMINMAX', '/DD3D_UMD_INTERFACE_VERSION=0x5002',
        '-Wno-microsoft-anon-tag', "-I$BridgeInc", "-I$ApiInc"
    ) + $SysIncArgs + @("/Fo$obj", $src)
    & $ClangCl @cArgs
    if ($LASTEXITCODE -ne 0) { throw "Test compile failed: $src" }
}
$TExe = Join-Path $TestOut 'test_d3d12_umd.exe'
& $Linker /nologo /SUBSYSTEM:CONSOLE /MACHINE:X64 "/OUT:$TExe" `
  "/LIBPATH:$(Join-Path $VcRoot 'lib\x64')" "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\um\x64")" "/LIBPATH:$(Join-Path $SdkRoot "Lib\$SdkVer\ucrt\x64")" `
  @TObjs kernel32.lib gdi32.lib advapi32.lib msvcrt.lib ucrt.lib vcruntime.lib
if ($LASTEXITCODE -ne 0) { throw 'Test link failed' }
& $TExe
if ($LASTEXITCODE -ne 0) { throw "test_d3d12_umd.exe FAILED ($LASTEXITCODE)" }
Write-Host 'ALL_D3D12_3ARCH_AND_HOST_TEST_PASS=1'
