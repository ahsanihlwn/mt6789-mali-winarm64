$ErrorActionPreference = "Stop"

$Root = "D:\PORT\iOS 27\MT6789__WINDRIVER"
$LlvmSrc = "$Root\external\clvk\external\clspv\third_party\llvm\llvm"
$SpirvSrc = "$LlvmSrc\lib\Target\SPIRV"
$LlvmBuild = "$Root\windrv\mesa\build\clspv-x64\third_party\llvm"
$OutDir = "$Root\windrv\mesa\build\exp-llvm-spirv-x64"
$GenDir = "$OutDir\gen"
$ObjDir = "$OutDir\obj"

New-Item -ItemType Directory -Force -Path $GenDir, $ObjDir | Out-Null

$Tblgen = "$LlvmBuild\bin\llvm-tblgen.exe"
$ClangCl = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
$LlvmAr = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\llvm-ar.exe"
$Ninja = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
$VcInc = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\include"
$SdkInc = "C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0"

Write-Host "=== Step 1: Generating 8 LLVM 24 SPIRV TableGen headers ==="
$TgInc = @("-I", "$LlvmSrc\include", "-I", "$LlvmBuild\include", "-I", $SpirvSrc)
$TgJobs = @(
    @("-gen-asm-writer", "$SpirvSrc\SPIRV.td", "$GenDir\SPIRVGenAsmWriter.inc"),
    @("-gen-instr-info", "$SpirvSrc\SPIRV.td", "$GenDir\SPIRVGenInstrInfo.inc"),
    @("-gen-emitter", "$SpirvSrc\SPIRV.td", "$GenDir\SPIRVGenMCCodeEmitter.inc"),
    @("-gen-register-info", "$SpirvSrc\SPIRV.td", "$GenDir\SPIRVGenRegisterInfo.inc"),
    @("-gen-register-bank", "$SpirvSrc\SPIRV.td", "$GenDir\SPIRVGenRegisterBank.inc"),
    @("-gen-subtarget", "$SpirvSrc\SPIRV.td", "$GenDir\SPIRVGenSubtargetInfo.inc"),
    @("-gen-searchable-tables", "$SpirvSrc\SPIRV.td", "$GenDir\SPIRVGenTables.inc"),
    @("-gen-opt-parser-defs", "$SpirvSrc\SPIRVOptions.td", "$GenDir\SPIRVOptions.inc"),
    @("-gen-global-isel", "--gisel-extended-llt", "$SpirvSrc\SPIRV.td", "$GenDir\SPIRVGenGlobalISel.inc"),
    @("-gen-global-isel-combiner", "--gisel-extended-llt", "-combiners=SPIRVPreLegalizerCombiner", "$SpirvSrc\SPIRV.td", "$GenDir\SPIRVGenPreLegalizeGICombiner.inc")
)

New-Item -ItemType Directory -Force -Path "$GenDir\llvm\Config" | Out-Null
Set-Content -Path "$GenDir\llvm\Config\Targets.def" -Value "LLVM_TARGET(SPIRV)`n#undef LLVM_TARGET`n" -Encoding ASCII
Set-Content -Path "$GenDir\llvm\Config\AsmPrinters.def" -Value "LLVM_ASM_PRINTER(SPIRV)`n#undef LLVM_ASM_PRINTER`n" -Encoding ASCII
Set-Content -Path "$GenDir\llvm\Config\AsmParsers.def" -Value "#undef LLVM_ASM_PARSER`n" -Encoding ASCII
Set-Content -Path "$GenDir\llvm\Config\Disassemblers.def" -Value "#undef LLVM_DISASSEMBLER`n" -Encoding ASCII
Set-Content -Path "$GenDir\llvm\Config\TargetMCAs.def" -Value "#undef LLVM_TARGETMCA`n" -Encoding ASCII
Set-Content -Path "$GenDir\llvm\Config\TargetExegesis.def" -Value "#undef LLVM_EXEGESIS`n" -Encoding ASCII

foreach ($job in $TgJobs) {
    $outFile = $job[-1]
    $inFile = $job[-2]
    $flags = $job[0..($job.Length - 3)]
    if (-not (Test-Path $outFile)) {
        Write-Host "  tblgen -> $(Split-Path $outFile -Leaf)"
        & $Tblgen @flags @TgInc $inFile -o $outFile
        if ($LASTEXITCODE -ne 0) { throw "llvm-tblgen failed for $outFile" }
    }
}

Write-Host "=== Step 2: Generating parallel Ninja build for 52 SPIRV target sources ==="
$CppFiles = Get-ChildItem $SpirvSrc -Recurse -Filter "*.cpp" | Sort-Object FullName

function Escape-Ninja([string]$s) {
    return $s.Replace('$', '$$').Replace(':', '$:').Replace(' ', '$ ')
}

$Flags = @(
    "/nologo", "/utf-8", "/O2", "/Ob2", "/DNDEBUG", "/MT", "/Gw", "/Oi", "/bigobj",
    "/Zc:inline", "/Zc:__cplusplus", "/permissive-", "/EHs-c-", "/GR-", "-std:c++17",
    "-Wno-error", "-w",
    "-DUNICODE", "-D_UNICODE", "-D_HAS_EXCEPTIONS=0",
    "-D_CRT_NONSTDC_NO_DEPRECATE", "-D_CRT_NONSTDC_NO_WARNINGS",
    "-D_CRT_SECURE_NO_DEPRECATE", "-D_CRT_SECURE_NO_WARNINGS",
    "-D_SCL_SECURE_NO_DEPRECATE", "-D_SCL_SECURE_NO_WARNINGS",
    "-D__STDC_CONSTANT_MACROS", "-D__STDC_FORMAT_MACROS", "-D__STDC_LIMIT_MACROS",
    "-D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH",
    "`"-I$GenDir`"",
    "`"-I$SpirvSrc`"",
    "`"-I$LlvmBuild\include`"",
    "`"-I$LlvmSrc\include`"",
    "/imsvc", "`"$VcInc`"",
    "/imsvc", "`"$SdkInc\ucrt`"",
    "/imsvc", "`"$SdkInc\shared`"",
    "/imsvc", "`"$SdkInc\um`""
) -join " "

$sb = [System.Text.StringBuilder]::new()
[void]$sb.AppendLine("rule cxx")
[void]$sb.AppendLine("  command = `"$ClangCl`" $Flags /c `$in /Fo`$out")
[void]$sb.AppendLine("  description = CXX `$out")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("rule ar")
[void]$sb.AppendLine("  command = `"$LlvmAr`" rcs `$out @`$out.rsp")
[void]$sb.AppendLine("  rspfile = `$out.rsp")
[void]$sb.AppendLine("  rspfile_content = `$in")
[void]$sb.AppendLine("  description = AR `$out")
[void]$sb.AppendLine("")

$Objs = @()
foreach ($f in $CppFiles) {
    $rel = $f.FullName.Substring($SpirvSrc.Length + 1).Replace('\', '_')
    $obj = "$ObjDir\$rel.obj"
    $Objs += $obj
    [void]$sb.AppendLine("build $(Escape-Ninja $obj): cxx $(Escape-Ninja $f.FullName)")
}

$OutLib = "$OutDir\LLVMSPIRV.lib"
[void]$sb.AppendLine("")
$EscObjs = ($Objs | ForEach-Object { Escape-Ninja $_ }) -join " "
[void]$sb.AppendLine("build $(Escape-Ninja $OutLib): ar $EscObjs")
[void]$sb.AppendLine("default $(Escape-Ninja $OutLib)")

Set-Content -Path "$OutDir\build.ninja" -Value $sb.ToString() -Encoding ASCII

Write-Host "=== Step 3: Building LLVMSPIRV.lib ($($CppFiles.Count) files) ==="
& $Ninja -C $OutDir
if ($LASTEXITCODE -ne 0) { throw "LLVMSPIRV.lib build failed" }

$lib = Get-Item $OutLib
Write-Host "BUILT: $($lib.FullName) ($($lib.Length) bytes)"
