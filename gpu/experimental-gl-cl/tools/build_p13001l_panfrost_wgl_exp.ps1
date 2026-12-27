param(
    [ValidateSet("x64", "arm64", "x86")]
    [string]$Arch = "x64"
)

$ErrorActionPreference = "Stop"

$Root = "D:\PORT\iOS 27\MT6789__WINDRIVER"
$MesaSrc = "$Root\external\mesa-d3d10-v9-lab"
$BDir = "$Root\windrv\mesa\build\exp-panfrost-wgl-$Arch"

switch ($Arch) {
    "x64" {
        $CrossFile = "$Root\windrv\mesa\build\cross-x64.ini"
        $DllName = "RennsProject_panfrost_gl_exp_x64"
        $AnchorLib = '"libcmt\.lib"'
        $Vscrt = "mt"
    }
    "arm64" {
        $CrossFile = "$Root\windrv\mesa\build\cross-arm64-wgl-exp.ini"
        $DllName = "RennsProject_panfrost_gl_exp_arm64"
        $AnchorLib = '"ucrt\.lib"'
        $Vscrt = "md"
    }
    "x86" {
        $CrossFile = "$Root\windrv\mesa\build\cross-x86.ini"
        $DllName = "RennsProject_panfrost_gl_exp_wow"
        $AnchorLib = '"libcmt\.lib"'
        $Vscrt = "mt"
    }
}

$env:PATH = "$Root\windrv\mesa\.venv\Scripts;$Root\external\winflexbison;C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\Ninja;C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin;" + $env:PATH

if (-not (Test-Path "$BDir\build.ninja")) {
    Write-Host "=== Meson setup ($Arch -> $DllName.dll) ==="
    & "$Root\windrv\mesa\.venv\Scripts\meson.exe" setup $BDir $MesaSrc `
        -Dbuildtype=release -Dwrap_mode=nodownload -Db_ndebug=true "-Db_vscrt=$Vscrt" `
        -Dplatforms=windows -Dgallium-drivers=panfrost '-Dvulkan-drivers=' `
        -Dmali-d3d10-lab=false -Dpanfrost-pregen=true '-Dpanfrost-kmds=panfrost,panthor' `
        -Dopengl=true -Dgles1=disabled -Dgles2=disabled -Dglx=disabled `
        -Degl=disabled -Dgbm=disabled -Dllvm=disabled -Dxmlconfig=disabled `
        '-Dvideo-codecs=' -Dmicrosoft-clc=disabled -Dspirv-to-dxil=false `
        -Dshader-cache=disabled -Dcpp_rtti=false -Dzstd=disabled `
        -Dbuild-tests=false '-Dzlib:default_library=static' `
        "-Dgallium-wgl-dll-name=$DllName" "--cross-file=$CrossFile"
    if ($LASTEXITCODE -ne 0) { throw "meson setup failed ($Arch)" }
}

# Fix Bug A: enforce Mesa libmesa_util_c11.a BEFORE libucrt.lib / ucrt.lib
# and fix Meson's x64 host-probed /MACHINE:x64 -> /MACHINE:arm64 when cross-compiling ARM64.
$bn = "$BDir\build.ninja"
$txt = Get-Content $bn -Raw
$patched = $false
$C11PreLib = if ($Arch -eq "arm64") { '"src/c11/impl/libmesa_util_c11.a"' } else { '"/WHOLEARCHIVE:src/c11/impl/libmesa_util_c11.a"' }
if ($txt -match '"/WHOLEARCHIVE:src/c11/impl/libmesa_util_c11\.a"' -and $Arch -eq "arm64") {
    $txt = $txt -replace '"/WHOLEARCHIVE:src/c11/impl/libmesa_util_c11\.a"', '"src/c11/impl/libmesa_util_c11.a"'
    $patched = $true
    Write-Host "Switched ARM64 C11 pre-link to lazy archive before ucrt.lib in $bn"
}
if ($txt -notmatch 'libmesa_util_c11\.a" "ucrt\.lib|WHOLEARCHIVE:src/c11/impl/libmesa_util_c11\.a') {
    $txt = $txt -replace "($AnchorLib)", "$C11PreLib `$1"
    $patched = $true
    Write-Host "Patched C11 mutex link order in $bn"
}
if ($Arch -eq "arm64" -and $txt -match '/MACHINE:x64') {
    $txt = $txt -replace '/MACHINE:x64', '/MACHINE:arm64'
    $patched = $true
    Write-Host "Patched /MACHINE:x64 -> /MACHINE:arm64 in $bn"
}
if ($patched) {
    Set-Content -Path $bn -Value $txt -NoNewline
}

# Avoid win_flex temp-file collision when glcpp-lex and glsl_lexer run concurrently
Write-Host "=== Pre-generating flex lexers serially (-j1) ==="
& ninja -C $BDir -j1 src/compiler/glsl/glcpp/glcpp-lex.c src/compiler/glsl/glsl_lexer.cpp
if ($LASTEXITCODE -ne 0) { throw "flex pre-gen failed ($Arch)" }

Write-Host "=== Building $DllName.dll ==="
& ninja -C $BDir "src/gallium/targets/wgl/$DllName.dll"
if ($LASTEXITCODE -ne 0) { throw "ninja build failed ($Arch)" }

$out = Get-Item "$BDir\src\gallium\targets\wgl\$DllName.dll"
Write-Host "BUILT: $($out.FullName) ($($out.Length) bytes)"
