$ErrorActionPreference = 'Stop'
$root  = 'd:\PORT\iOS 27\edk2-UEFI-mtk'
$dir   = 'C:\Users\ahsanihlwn\.gemini\antigravity\brain\a5c981f1-b0cc-4d73-a41b-51ba69298431\scratch\mtk-mali-pciview'
$busPkg= Join-Path $dir 'BusPkg'
$epPkg = Join-Path $dir 'EpPkg'
if (Test-Path $busPkg) { Remove-Item -Recurse -Force $busPkg }
if (Test-Path $epPkg)  { Remove-Item -Recurse -Force $epPkg }
New-Item -ItemType Directory -Force -Path $busPkg, $epPkg | Out-Null

$wdk   = Join-Path $root '.cache\p13001l-port\windows-wdk\extracted\c'
$sdk   = 'C:\Program Files (x86)\Windows Kits\10'
$vc    = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools'
$clang = Join-Path $vc 'Llvm\bin\clang.exe'
$link  = Join-Path $vc 'MSVC\14.50.35717\bin\Hostx64\x64\link.exe'
$dump  = Join-Path $vc 'MSVC\14.50.35717\bin\Hostx64\x64\dumpbin.exe'
$cert  = Join-Path $root '.cache\p13001l-port\windows-pogo-cert'
$sign  = Join-Path $sdk 'bin\10.0.26100.0\x64\signtool.exe'
$cat   = Join-Path $wdk 'bin\10.0.26100.0\x86\Inf2Cat.exe'

$flags = @(
  '--target=aarch64-pc-windows-msvc', '-fms-extensions', '-fms-compatibility',
  '-ffreestanding', '-fno-stack-protector', '-O2',
  '-D_ARM64_', '-D_WIN64', '-D_WIN32_WINNT=0x0a00',
  '-D_KERNEL_MODE', '-DNTDDI_VERSION=0x0a00000e',
  '-DKMDF_VERSION_MAJOR=1', '-DKMDF_VERSION_MINOR=33',
  '-Wno-pragma-pack', '-Wno-microsoft-anon-tag', '-Wno-ignored-attributes',
  '-isystem', "$wdk\Include\10.0.26100.0\km",
  '-isystem', "$wdk\Include\10.0.26100.0\km\crt",
  '-isystem', "$wdk\Include\wdf\kmdf\1.33",
  '-isystem', "$sdk\Include\10.0.26100.0\shared",
  '-isystem', "$sdk\Include\10.0.26100.0\um",
  '-isystem', "$sdk\Include\10.0.26100.0\ucrt"
)

& $clang @flags -c "$dir\MtkMaliPciBus.c" -o "$dir\MtkMaliPciBus.obj"
if ($LASTEXITCODE -ne 0) { throw 'Compile MtkMaliPciBus.c failed' }

$km  = Join-Path $wdk 'Lib\10.0.26100.0\km\ARM64'
$wdf = Join-Path $wdk 'Lib\wdf\kmdf\ARM64\1.33'
& $link /nologo /driver /kernel /subsystem:native /machine:ARM64 /entry:FxDriverEntry `
  /nodefaultlib /release /integritycheck /ignore:4257 "/out:$busPkg\MtkMaliPciBus.sys" `
  "/libpath:$km" "/libpath:$wdf" "$dir\MtkMaliPciBus.obj" `
  wdfdriverentry.lib wdfldr.lib ntoskrnl.lib hal.lib libcntpr.lib bufferoverflowfastfailk.lib
if ($LASTEXITCODE -ne 0) { throw 'Link MtkMaliPciBus.sys failed' }

$imp = & $dump /nologo /imports "$busPkg\MtkMaliPciBus.sys"
if ($imp -match '__chkstk') { throw 'Unexpected __chkstk!' }
Write-Host 'IMPORTS_CLEAN'

Copy-Item "$dir\MtkMaliPciBus.inf" "$busPkg\MtkMaliPciBus.inf"
& $sign sign /fd SHA256 /f "$cert\test.pfx" /p p13001l-local-test "$busPkg\MtkMaliPciBus.sys" | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'Sign sys failed' }
& $cat "/driver:$busPkg" /os:10_GE_ARM64 /verbose *> "$dir\inf2cat_bus.log"
if ($LASTEXITCODE -ne 0) { Get-Content "$dir\inf2cat_bus.log" | Select-Object -Last 20; throw 'Inf2Cat bus failed' }
& $sign sign /fd SHA256 /f "$cert\test.pfx" /p p13001l-local-test "$busPkg\MtkMaliPciBus.cat" | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'Sign bus cat failed' }

Copy-Item "$dir\MtkMaliPciView.inf" "$epPkg\MtkMaliPciView.inf"
& $cat "/driver:$epPkg" /os:10_GE_ARM64 /verbose *> "$dir\inf2cat_ep.log"
if ($LASTEXITCODE -ne 0) { Get-Content "$dir\inf2cat_ep.log" | Select-Object -Last 20; throw 'Inf2Cat ep failed' }
& $sign sign /fd SHA256 /f "$cert\test.pfx" /p p13001l-local-test "$epPkg\MtkMaliPciView.cat" | Out-Null
if ($LASTEXITCODE -ne 0) { throw 'Sign ep cat failed' }

Write-Host '=== MTKMALIPCIVIEW PACKAGES BUILT & SIGNED ==='
Get-ChildItem $busPkg, $epPkg -File | ForEach-Object { "{0,-24} {1,8} {2}" -f $_.Name, $_.Length, (Get-FileHash $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant() }
