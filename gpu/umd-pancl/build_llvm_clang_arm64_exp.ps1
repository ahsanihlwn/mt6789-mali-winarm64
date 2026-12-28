$ErrorActionPreference = "Stop"

$Root       = "D:\PORT\iOS 27\MT6789__WINDRIVER"
$LlvmSrc    = "$Root\external\clvk\external\clspv\third_party\llvm\llvm"
$SpirvSrc   = "$LlvmSrc\lib\Target\SPIRV"
$HostBin    = "$Root\windrv\mesa\build\clspv-x64\third_party\llvm\bin"
$BuildDir   = "$Root\windrv\mesa\build\exp-llvm-arm64"
$SpirvOut   = "$Root\windrv\mesa\build\exp-llvm-spirv-arm64"
$GenDir     = "$SpirvOut\gen"
$ObjDir     = "$SpirvOut\obj"

$Cmake      = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
$Ninja      = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja\ninja.exe"
$ClangCl    = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe"
$LlvmAr     = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\llvm-ar.exe"
$LlvmLib    = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\llvm-lib.exe"
$LldLink    = "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\lld-link.exe"
$VcInc      = "C:/Program Files (x86)/Microsoft Visual Studio/18/BuildTools/VC/Tools/MSVC/14.50.35717/include"
$SdkInc     = "C:/Program Files (x86)/Windows Kits/10/Include/10.0.26100.0"

New-Item -ItemType Directory -Force -Path $BuildDir, $GenDir, $ObjDir | Out-Null

# Clean toolchain file avoids PowerShell/CMake space-splitting in /imsvc paths
$Toolchain = "$BuildDir\arm64_llvm_toolchain.cmake"
@"
set(CMAKE_SYSTEM_NAME Windows)
set(CMAKE_SYSTEM_PROCESSOR ARM64)
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_C_COMPILER_TARGET aarch64-pc-windows-msvc)
set(CMAKE_CXX_COMPILER_TARGET aarch64-pc-windows-msvc)
set(CMAKE_C_COMPILER "C:/Program Files (x86)/Microsoft Visual Studio/18/BuildTools/VC/Tools/Llvm/x64/bin/clang-cl.exe")
set(CMAKE_CXX_COMPILER "C:/Program Files (x86)/Microsoft Visual Studio/18/BuildTools/VC/Tools/Llvm/x64/bin/clang-cl.exe")
set(CMAKE_AR "C:/Program Files (x86)/Microsoft Visual Studio/18/BuildTools/VC/Tools/Llvm/x64/bin/llvm-lib.exe")
set(CMAKE_LINKER "C:/Program Files (x86)/Microsoft Visual Studio/18/BuildTools/VC/Tools/Llvm/x64/bin/lld-link.exe")
set(CMAKE_STATIC_LINKER_FLAGS_INIT "/machine:arm64")
set(CMAKE_EXE_LINKER_FLAGS_INIT "/machine:arm64")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "/machine:arm64")
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
set(CMAKE_C_FLAGS_INIT "--target=aarch64-pc-windows-msvc /MD -w")
set(CMAKE_CXX_FLAGS_INIT "--target=aarch64-pc-windows-msvc /MD /EHs-c- /GR- -D_HAS_EXCEPTIONS=0 -D_ALLOW_COMPILER_AND_STL_VERSION_MISMATCH -w")
include_directories(SYSTEM
  "$VcInc"
  "$SdkInc/ucrt"
  "$SdkInc/shared"
  "$SdkInc/um"
)
"@ | Set-Content -Path $Toolchain -Encoding ASCII

if (-not (Test-Path "$BuildDir\build.ninja")) {
    # Clean stale CMakeCache if a previous configure failed
    if (Test-Path "$BuildDir\CMakeCache.txt") { Remove-Item -Force "$BuildDir\CMakeCache.txt" }
    if (Test-Path "$BuildDir\CMakeFiles") { Remove-Item -Recurse -Force "$BuildDir\CMakeFiles" }
    Write-Host "=== Step 1: Configuring Native ARM64 LLVM 24 + Clang 24 (ZERO x86/Prism, ZERO MLIR) ==="
    & $Cmake -G Ninja `
        -S "$LlvmSrc" `
        -B "$BuildDir" `
        -DCMAKE_TOOLCHAIN_FILE="$Toolchain" `
        -DCMAKE_BUILD_TYPE=Release `
        -DLLVM_HOST_TRIPLE=aarch64-pc-windows-msvc `
        -DLLVM_DEFAULT_TARGET_TRIPLE=spirv64-unknown-unknown `
        -DLLVM_TARGETS_TO_BUILD="" `
        -DLLVM_ENABLE_PROJECTS=clang `
        -DCLANG_ENABLE_CIR=OFF `
        -DLLVM_ENABLE_ASSERTIONS=OFF `
        -DLLVM_ENABLE_EH=OFF `
        -DLLVM_ENABLE_RTTI=OFF `
        -DLLVM_ENABLE_ZLIB=OFF `
        -DLLVM_ENABLE_ZSTD=OFF `
        -DLLVM_ENABLE_LIBXML2=OFF `
        -DLLVM_ENABLE_DIA_SDK=OFF `
        -DLLVM_BUILD_TOOLS=OFF `
        -DLLVM_INCLUDE_TOOLS=ON `
        -DLLVM_INCLUDE_TESTS=OFF `
        -DLLVM_INCLUDE_BENCHMARKS=OFF `
        -DLLVM_INCLUDE_EXAMPLES=OFF `
        -DLLVM_INCLUDE_DOCS=OFF `
        -DLLVM_INCLUDE_UTILS=OFF `
        -DCLANG_BUILD_TOOLS=OFF `
        -DCLANG_INCLUDE_TESTS=OFF `
        -DCLANG_INCLUDE_DOCS=OFF `
        -DCLANG_ENABLE_STATIC_ANALYZER=OFF `
        -DCLANG_ENABLE_ARCMT=OFF `
        -DCLANG_ENABLE_OBJC_REWRITER=OFF `
        -DCLANG_ENABLE_LIBXML2=OFF `
        -DLLVM_NATIVE_TOOL_DIR="$HostBin" `
        -DLLVM_TABLEGEN="$HostBin\llvm-tblgen.exe" `
        -DLLVM_MIN_TABLEGEN="$HostBin\llvm-min-tblgen.exe" `
        -DCLANG_TABLEGEN="$HostBin\clang-tblgen.exe"
    if ($LASTEXITCODE -ne 0) { throw "CMake configure for ARM64 LLVM+Clang failed" }
}

Write-Host "=== Step 2: Building Native ARM64 LLVM 24 + Clang 24 Static Libraries (32 threads) ==="
$Targets = @(
    "clangFrontend", "clangCodeGen", "clangSema", "clangParse", "clangAST",
    "clangLex", "clangBasic", "clangDriver", "clangSerialization", "clangEdit",
    "clangAnalysis", "clangOptions", "clangSupport", "clangAPINotes",
    "LLVMPasses", "LLVMCodeGen", "LLVMGlobalISel", "LLVMSelectionDAG",
    "LLVMAsmPrinter", "LLVMMC", "LLVMTarget", "LLVMScalarOpts",
    "LLVMInstCombine", "LLVMTransformUtils", "LLVMVectorize", "LLVMipo",
    "LLVMAnalysis", "LLVMCore", "LLVMSupport", "LLVMBinaryFormat",
    "LLVMBitWriter", "LLVMBitReader", "LLVMIRReader", "LLVMIRPrinter",
    "LLVMObject", "LLVMOption", "LLVMTargetParser", "LLVMDemangle",
    "LLVMRemarks", "LLVMBitstreamReader", "LLVMProfileData", "LLVMMCParser",
    "LLVMDebugInfoCodeView", "LLVMDebugInfoDWARF", "LLVMFrontendOpenMP",
    "LLVMFrontendOffloading", "LLVMLinker", "LLVMObjCARCOpts", "LLVMCoroutines",
    "LLVMCoverage", "LLVMCFGuard", "LLVMCodeGenTypes", "LLVMTextAPI",
    "LLVMAggressiveInstCombine", "LLVMInstrumentation", "LLVMSandboxIR",
    "LLVMCodeGenData", "LLVMCGData", "LLVMHipStdPar", "LLVMFrontendAtomic",
    "LLVMFrontendDriver", "LLVMFrontendHLSL", "LLVMWindowsDriver"
)

$NinjaTargetsRaw = & $Ninja -C "$BuildDir" -t targets all 2>$null
$ValidSet = [System.Collections.Generic.HashSet[string]]::new()
foreach ($line in $NinjaTargetsRaw) {
    $colon = $line.IndexOf(':')
    if ($colon -gt 0) { [void]$ValidSet.Add($line.Substring(0, $colon)) }
}
$BuildTargets = @($Targets | Where-Object { $ValidSet.Contains($_) })
Write-Host "Building $($BuildTargets.Count) native ARM64 LLVM/Clang targets..."
& $Ninja -C "$BuildDir" @BuildTargets
if ($LASTEXITCODE -ne 0) { throw "Ninja ARM64 LLVM/Clang build failed" }

Write-Host "=== Step 3: Building Native ARM64 LLVMSPIRV.lib (52 files, --gisel-extended-llt) ==="
$Tblgen = "$HostBin\llvm-tblgen.exe"
$TgInc = @("-I", "$LlvmSrc\include", "-I", "$BuildDir\include", "-I", $SpirvSrc)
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
    $inFile  = $job[-2]
    $flags   = $job[0..($job.Length - 3)]
    if (-not (Test-Path $outFile)) {
        & $Tblgen @flags @TgInc $inFile -o $outFile
        if ($LASTEXITCODE -ne 0) { throw "llvm-tblgen failed for $outFile" }
    }
}

$CppFiles = Get-ChildItem $SpirvSrc -Recurse -Filter "*.cpp" | Sort-Object FullName
function Escape-Ninja([string]$s) { return $s.Replace('$', '$$').Replace(':', '$:').Replace(' ', '$ ') }

$SpirvFlags = @(
    "/clang:--target=aarch64-pc-windows-msvc",
    "/nologo", "/utf-8", "/O2", "/Ob2", "/DNDEBUG", "/MD", "/Gw", "/Oi", "/bigobj",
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
    "`"-I$BuildDir\include`"",
    "`"-I$LlvmSrc\include`"",
    "/imsvc", "`"C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.50.35717\include`"",
    "/imsvc", "`"C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0\ucrt`"",
    "/imsvc", "`"C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0\shared`"",
    "/imsvc", "`"C:\Program Files (x86)\Windows Kits\10\Include\10.0.26100.0\um`""
) -join " "

$sb = [System.Text.StringBuilder]::new()
[void]$sb.AppendLine("rule cxx")
[void]$sb.AppendLine("  command = `"$ClangCl`" $SpirvFlags /c `$in /Fo`$out")
[void]$sb.AppendLine("  description = ARM64 CXX `$out")
[void]$sb.AppendLine("")
[void]$sb.AppendLine("rule ar")
[void]$sb.AppendLine("  command = `"$LlvmAr`" rcs `$out @`$out.rsp")
[void]$sb.AppendLine("  rspfile = `$out.rsp")
[void]$sb.AppendLine("  rspfile_content = `$in")
[void]$sb.AppendLine("  description = ARM64 AR `$out")
[void]$sb.AppendLine("")

$Objs = @()
foreach ($f in $CppFiles) {
    $rel = $f.FullName.Substring($SpirvSrc.Length + 1).Replace('\', '_')
    $obj = "$ObjDir\$rel.obj"
    $Objs += $obj
    [void]$sb.AppendLine("build $(Escape-Ninja $obj): cxx $(Escape-Ninja $f.FullName)")
}
$OutLib = "$SpirvOut\LLVMSPIRV.lib"
$EscObjs = ($Objs | ForEach-Object { Escape-Ninja $_ }) -join " "
[void]$sb.AppendLine("")
[void]$sb.AppendLine("build $(Escape-Ninja $OutLib): ar $EscObjs")
[void]$sb.AppendLine("default $(Escape-Ninja $OutLib)")
Set-Content -Path "$SpirvOut\build.ninja" -Value $sb.ToString() -Encoding ASCII

& $Ninja -C "$SpirvOut"
if ($LASTEXITCODE -ne 0) { throw "ARM64 LLVMSPIRV.lib build failed" }

Write-Host "ARM64_LLVM_CLANG_SPIRV=PASS ($OutLib : $((Get-Item $OutLib).Length) bytes)"
