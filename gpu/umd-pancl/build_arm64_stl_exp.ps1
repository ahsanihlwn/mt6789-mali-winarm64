$ErrorActionPreference = "Stop"

$Root      = "D:\PORT\iOS 27\MT6789__WINDRIVER"
$StlDir    = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\crt\src\stl"
$CrtInc    = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\crt\src\vcruntime"
$VcInc     = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\include"
$SdkInc    = "C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0"
$ClangCl   = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
$LlvmAr    = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\llvm-ar.exe"
$Ninja     = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
$PanclSrc  = "$Root\windrv\mesa\exp-pancl"
$OutDir    = "$Root\windrv\mesa\build\exp-llvm-arm64\stl"
$OutLib    = "$Root\windrv\mesa\build\exp-llvm-arm64\lib\arm64_stl_exp.lib"

New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

# Core Microsoft STL implementation files needed by Clang 24 + LLVM 24 on native ARM64
$StlFiles = @(
    "cerr.cpp", "cin.cpp", "clog.cpp", "cout.cpp",
    "fiopen.cpp", "instances.cpp", "iomanip.cpp",
    "ios.cpp", "iosptrs.cpp", "iostream.cpp",
    "locale.cpp", "locale0.cpp", "nothrow.cpp",
    "ppltasks.cpp", "taskscheduler.cpp",
    "stdhndlr.cpp", "stdthrow.cpp",
    "StlCompareStringA.cpp", "StlCompareStringW.cpp",
    "StlLCMapStringA.cpp", "StlLCMapStringW.cpp",
    "syserror.cpp",
    "winapinls.cpp", "winapisupp.cpp",
    "xdateord.cpp", "xdint.cpp", "xdnorm.cpp", "xdscale.cpp", "xdtento.cpp",
    "xdtest.cpp", "xdunscal.cpp", "xfdint.cpp", "xfdnorm.cpp", "xfdscale.cpp",
    "xfdtento.cpp", "xfdtest.cpp", "xfdunsca.cpp", "xferaise.cpp", "xfprec.cpp", "xfvalues.cpp",
    "xgetwctype.cpp", "xldint.cpp", "xldscale.cpp", "xldtento.cpp", "xldtest.cpp",
    "xldunsca.cpp", "xlocale.cpp", "xlock.cpp", "xlprec.cpp", "xlvalues.cpp",
    "xmbtowc.cpp", "xmtx.cpp", "xprec.cpp",
    "xrngdev.cpp", "xstod.cpp", "xstof.cpp", "xstoflt.cpp",
    "xstol.cpp", "xstold.cpp", "xstoll.cpp", "xstopfx.cpp",
    "xstoul.cpp", "xstoull.cpp", "xstoxflt.cpp",
    "xstrcoll.cpp", "xstrxfrm.cpp", "xtowlower.cpp", "xtowupper.cpp",
    "xvalues.cpp", "xwctomb.cpp", "_tolower.cpp", "_toupper.cpp"
)

function Esc([string]$s) { return $s.Replace('$','$$').Replace(':','$:').Replace(' ','$ ') }

# Compile Microsoft STL sources with -D_CRTBLD -DCRTDLL2 so symbols match /MD __declspec(dllimport)
# via lld-link's local symbol binding (ZERO MSVCP140.dll runtime dependency!).
$StlFlags = @(
    "/clang:--target=aarch64-pc-windows-msvc",
    "/nologo", "/utf-8", "/O2", "/DNDEBUG", "/MD", "/EHs-c-", "/GR-", "/std:c++20",
    "-w", "-D_ARM64_", "-D_CRTBLD", "-DCRTDLL2", "-D_DLL_CPPLIB", "-D_HAS_EXCEPTIONS=0",
    "/FI`"$PanclSrc\arm64_stl_compat.h`"",
    "-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH",
    "-D_WIN32_WINNT=0x0A00", "-DNTDDI_VERSION=0x0A000010",
    "`"-I$StlDir`"",
    "`"-I$CrtInc`"",
    "/imsvc", "`"$VcInc`"",
    "/imsvc", "`"$SdkInc\ucrt`"",
    "/imsvc", "`"$SdkInc\shared`"",
    "/imsvc", "`"$SdkInc\um`""
) -join " "

$ExtraFlags = @(
    "/clang:--target=aarch64-pc-windows-msvc",
    "/nologo", "/utf-8", "/O2", "/DNDEBUG", "/MD", "/EHs-c-", "/GR-", "/std:c++20",
    "-w", "-D_HAS_EXCEPTIONS=0", "-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH",
    "/imsvc", "`"$VcInc`"",
    "/imsvc", "`"$SdkInc\ucrt`"",
    "/imsvc", "`"$SdkInc\shared`"",
    "/imsvc", "`"$SdkInc\um`""
) -join " "

$sb = [System.Text.StringBuilder]::new()
[void]$sb.AppendLine("rule stl")
[void]$sb.AppendLine("  command = `"$ClangCl`" $StlFlags /c `$in /Fo`$out")
[void]$sb.AppendLine("  description = ARM64 STL `$out")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("rule extra")
[void]$sb.AppendLine("  command = `"$ClangCl`" $ExtraFlags /c `$in /Fo`$out")
[void]$sb.AppendLine("  description = ARM64 EXTRA `$out")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("rule ar")
[void]$sb.AppendLine("  command = `"$LlvmAr`" rcs `$out @`$out.rsp")
[void]$sb.AppendLine("  rspfile = `$out.rsp")
[void]$sb.AppendLine("  rspfile_content = `$in")
[void]$sb.AppendLine("  description = ARM64 AR `$out")
[void]$sb.AppendLine("")

$objs = @()
foreach ($f in $StlFiles) {
    $src = Join-Path $StlDir $f
    if (Test-Path $src) {
        $obj = Join-Path $OutDir ([IO.Path]::GetFileNameWithoutExtension($f) + ".obj")
        $objs += $obj
        [void]$sb.AppendLine("build $(Esc $obj): stl $(Esc $src)")
    }
}
$extraObj = Join-Path $OutDir "arm64_vcrt_extra.obj"
$objs += $extraObj
[void]$sb.AppendLine("build $(Esc $extraObj): extra $(Esc "$PanclSrc\arm64_vcrt_extra.cpp")")
[void]$sb.AppendLine("")
$escObjs = ($objs | ForEach-Object { Esc $_ }) -join " "
[void]$sb.AppendLine("build objs: phony $escObjs")
[void]$sb.AppendLine("default objs")

Set-Content -Path "$OutDir\build.ninja" -Value $sb.ToString() -Encoding ASCII
& $Ninja -C "$OutDir"
if ($LASTEXITCODE -ne 0) { throw "arm64_stl_exp objects build failed" }

# Strip /EXPORT:... directives emitted by -DCRTDLL2 from STL COFF .obj .drectve
# sections so RennsProject_pancl_full_exp_arm64.dll exports ONLY the 54 cl* APIs
# from pancl.def (zero leaked C++ STL exports!).
& python "$PanclSrc\strip_coff_exports.py" "$OutDir"
if ($LASTEXITCODE -ne 0) { throw "strip_coff_exports.py failed" }

if (Test-Path $OutLib) { Remove-Item -Force $OutLib }
$ArRsp = "$OutDir\arm64_stl_exp.ar.rsp"
($objs | ForEach-Object { "`"$_`"" }) | Set-Content -Path $ArRsp -Encoding ASCII
& $LlvmAr rcs "$OutLib" "@$ArRsp"
if ($LASTEXITCODE -ne 0) { throw "arm64_stl_exp.lib archive failed" }
Write-Host "BUILT NATIVE ARM64 STL (export-clean): $OutLib ($((Get-Item $OutLib).Length) bytes)"
