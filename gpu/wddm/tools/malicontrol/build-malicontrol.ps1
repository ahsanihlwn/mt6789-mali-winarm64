$ErrorActionPreference = 'Stop'
$root = 'D:\PORT\iOS 27\MT6789__WINDRIVER\windrv\wddm'
$srcDir = Join-Path $root 'tools\malicontrol'
$outDir = Join-Path $root 'build\malicontrol'
New-Item -ItemType Directory -Force -Path $outDir | Out-Null

$llvm = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin'
$clang = Join-Path $llvm 'clang-cl.exe'
$link  = Join-Path $llvm 'lld-link.exe'
$readobj = Join-Path $llvm 'llvm-readobj.exe'
$sdkInc = 'C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0'
$sdkLib = 'C:\Program Files (x86)\Windows Kits\10\Lib\10.0.26100.0'
$msvcDir = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717'

function Build-Arm64 {
    $aOut = Join-Path $outDir 'arm64'
    New-Item -ItemType Directory -Force -Path $aOut | Out-Null
    $cflags = @(
        '--target=aarch64-pc-windows-msvc', '/nologo', '/c', '/O2', '/W3', '/MD', '/Zl', '/GS-',
        '/DMALI_MINIMAL_CRT', '/D_CRT_SECURE_NO_WARNINGS',
        '/I', (Join-Path $root 'include'),
        '/imsvc', "$sdkInc\ucrt",
        '/imsvc', "$sdkInc\um",
        '/imsvc', "$sdkInc\shared"
    )
    $lflags = @(
        '/nologo', '/machine:ARM64', '/nodefaultlib',
        "/libpath:$sdkLib\ucrt\arm64",
        "/libpath:$sdkLib\um\arm64",
        'ucrt.lib', 'kernel32.lib', 'gdi32.lib', 'ntdll.lib'
    )
    $dllObj = Join-Path $aOut 'MaliControlDll.obj'
    $dllOut = Join-Path $aOut 'MaliControl.dll'
    & $clang @cflags "/Fo$dllObj" (Join-Path $srcDir 'MaliControlDll.c')
    if ($LASTEXITCODE -ne 0) { throw 'compile MaliControlDll (arm64) failed' }
    & $link @lflags '/dll' '/entry:DllMain' "/out:$dllOut" "/implib:$(Join-Path $aOut 'MaliControl.lib')" $dllObj
    if ($LASTEXITCODE -ne 0) { throw 'link MaliControl.dll (arm64) failed' }
    Write-Host "BUILT $dllOut ($((Get-Item $dllOut).Length) B, SHA256=$((Get-FileHash $dllOut).Hash.Substring(0,16)))"

    $cliObj = Join-Path $aOut 'mali_ctrl_cli.obj'
    $cliOut = Join-Path $aOut 'mali_ctrl_cli.exe'
    & $clang @cflags "/Fo$cliObj" (Join-Path $srcDir 'mali_ctrl_cli.c')
    if ($LASTEXITCODE -ne 0) { throw 'compile mali_ctrl_cli (arm64) failed' }
    & $link @lflags '/subsystem:console' '/entry:mainCRTStartup' "/out:$cliOut" $cliObj
    if ($LASTEXITCODE -ne 0) { throw 'link mali_ctrl_cli.exe (arm64) failed' }
    Write-Host "BUILT $cliOut ($((Get-Item $cliOut).Length) B, SHA256=$((Get-FileHash $cliOut).Hash.Substring(0,16)))"
}

function Build-XArch([string]$arch, [string]$target, [string]$machine) {
    $aOut = Join-Path $outDir $arch
    New-Item -ItemType Directory -Force -Path $aOut | Out-Null
    $cflags = @(
        "--target=$target", '/nologo', '/c', '/O2', '/W3', '/MT',
        '/D_CRT_SECURE_NO_WARNINGS',
        '/I', (Join-Path $root 'include'),
        '/imsvc', "$msvcDir\include",
        '/imsvc', "$sdkInc\ucrt",
        '/imsvc', "$sdkInc\um",
        '/imsvc', "$sdkInc\shared"
    )
    $lflags = @(
        '/nologo', "/machine:$machine",
        "/libpath:$msvcDir\lib\$arch",
        "/libpath:$sdkLib\ucrt\$arch",
        "/libpath:$sdkLib\um\$arch",
        'kernel32.lib', 'gdi32.lib', 'libcmt.lib', 'libucrt.lib', 'libvcruntime.lib'
    )
    $dllObj = Join-Path $aOut 'MaliControlDll.obj'
    $dllOut = Join-Path $aOut 'MaliControl.dll'
    & $clang @cflags "/Fo$dllObj" (Join-Path $srcDir 'MaliControlDll.c')
    if ($LASTEXITCODE -ne 0) { throw "compile MaliControlDll ($arch) failed" }
    & $link @lflags '/dll' "/out:$dllOut" "/implib:$(Join-Path $aOut 'MaliControl.lib')" $dllObj
    if ($LASTEXITCODE -ne 0) { throw "link MaliControl.dll ($arch) failed" }
    Write-Host "BUILT $dllOut ($((Get-Item $dllOut).Length) B, SHA256=$((Get-FileHash $dllOut).Hash.Substring(0,16)))"
}

Build-Arm64
Build-XArch -arch 'x64' -target 'x86_64-pc-windows-msvc' -machine 'X64'
Build-XArch -arch 'x86' -target 'i686-pc-windows-msvc'   -machine 'X86'

Write-Host "`nARM64 MaliControl.dll exports:"
& $readobj --coff-exports (Join-Path $outDir 'arm64\MaliControl.dll') | Select-String 'Name:'
