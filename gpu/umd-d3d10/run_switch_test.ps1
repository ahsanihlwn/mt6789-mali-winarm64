$ErrorActionPreference = 'Stop'
$Dir = 'E:\driver_from_D\Build\ExperimentalD3D\test_tgsi_switch'
$Fxc = 'C:\Program Files (x86)\Windows Kits\10\bin\10.0.26100.0\x64\fxc.exe'
$ClangCl = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\clang-cl.exe'
$LldLink = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\Llvm\x64\bin\lld-link.exe'
$NinjaX64 = 'D:\PORT\iOS 27\MT6789__WINDRIVER\windrv\mesa\build\d3d10-v9-lab-x64'
$MesaSrc  = 'E:\driver_from_D\MT6789__WINDRIVER\external\mesa-d3d10-v9-lab'
$SdkVer   = '10.0.26100.0'
$MsvcVer  = '14.50.35717'

$shaders = @{
    'sw_basic' = @'
cbuffer CB : register(b0) { int sel; float4 a, b, c; };
float4 main(float4 pos : SV_Position) : SV_Target {
    float4 o = float4(0,0,0,1);
    [forcecase] switch (sel) {
        case 0: o = a; break;
        case 1: o = b; break;
        case 2: o = c; break;
        default: o = a + b; break;
    }
    return o;
}
'@
    'sw_grouped_condbreak' = @'
cbuffer CB : register(b0) { int sel, cond; float4 a, b, c; };
float4 main(float4 pos : SV_Position) : SV_Target {
    int k = sel;
    float4 o = float4(0,0,0,1);
    [forcecase] switch (k) {
        case 0:
        case 1:
            k = 99;
            o = a;
            if (cond != 0) break;
            o = o + b;
            break;
        case 2:
        default:
            o = b + c;
            break;
    }
    return o;
}
'@
    'sw_default_first' = @'
cbuffer CB : register(b0) { int sel; float4 a, b; };
float4 main(float4 pos : SV_Position) : SV_Target {
    float4 o = float4(0,0,0,1);
    [forcecase] switch (sel) {
        default: o = a * 2.0; break;
        case 5:  o = b; break;
        case 7:  break;
    }
    return o;
}
'@
    'sw_nested' = @'
cbuffer CB : register(b0) { int s1, s2; float4 a, b, c; };
float4 main(float4 pos : SV_Position) : SV_Target {
    float4 o = float4(0,0,0,1);
    [forcecase] switch (s1) {
        case 0:
            [forcecase] switch (s2) {
                case 10: o = a; break;
                case 20: o = b; break;
                default: o = c; break;
            }
            break;
        default:
            o = a + c;
            break;
    }
    return o;
}
'@
    'sw_loop_break_ret' = @'
cbuffer CB : register(b0) { int n; float4 a, b; };
float4 main(float4 pos : SV_Position) : SV_Target {
    float4 acc = float4(0,0,0,1);
    [loop] for (int i = 0; i < n; i++) {
        [forcecase] switch (i & 3) {
            case 0:
                acc += a;
                break;
            case 1:
                acc += b;
                if (i == 5) return acc;
                break;
            default:
                acc *= 0.5;
                break;
        }
        if (i == 2) continue;
        acc += float4(0.1, 0.1, 0.1, 0.0);
    }
    return acc;
}
'@
    'sw_inner_loop' = @'
cbuffer CB : register(b0) { int sel, n; float4 a, b; };
float4 main(float4 pos : SV_Position) : SV_Target {
    float4 acc = float4(0,0,0,1);
    [forcecase] switch (sel) {
        case 0:
            [loop] for (int i = 0; i < n; i++) {
                if (i == 2) continue;
                if (i == 5) break;
                acc += a;
            }
            break;
        default:
            acc = b;
            break;
    }
    return acc;
}
'@
}

$dxbcPaths = @()
foreach ($k in ($shaders.Keys | Sort-Object)) {
    $hlsl = Join-Path $Dir "$k.hlsl"
    $dxbc = Join-Path $Dir "$k.dxbc"
    Set-Content -Path $hlsl -Value $shaders[$k] -Encoding ascii
    & $Fxc /nologo /T ps_4_1 /E main /Od /Fo $dxbc $hlsl | Out-Null
    if ($LASTEXITCODE -ne 0) { throw "fxc failed on $k" }
    $dxbcPaths += $dxbc
}
Write-Host "FXC_COMPILED=$($dxbcPaths.Count) DXBC SM4.1 switch shaders"

# Compile test_dxbc_switch.c (x64)
$obj = Join-Path $Dir 'test_dxbc_switch.obj'
$exe = Join-Path $Dir 'test_dxbc_switch.exe'
$cArgs = @(
    '/nologo', '/c', '/O2', '/MT', '/utf-8', '/clang:-std=c11',
    '/clang:--target=x86_64-pc-windows-msvc',
    "/FID:/PORT/iOS 27/MT6789__WINDRIVER/windrv/mesa/cross/msvc-compat.h",
    "-ID:/PORT/iOS 27/MT6789__WINDRIVER/windrv/mesa/cross/compat",
    "-I$NinjaX64\include", "-I$NinjaX64\src", "-I$NinjaX64\src\compiler", "-I$NinjaX64\src\compiler\nir",
    "-I$NinjaX64\src\gallium\auxiliary", "-I$NinjaX64\src\util", "-I$NinjaX64\src\util\format",
    "-I$MesaSrc\include", "-I$MesaSrc\include\winddk", "-I$MesaSrc\src",
    "-I$MesaSrc\src\gallium\include", "-I$MesaSrc\src\gallium\auxiliary",
    "-I$MesaSrc\src\gallium\frontends\d3d10umd",
    "-I$MesaSrc\src\compiler", "-I$MesaSrc\src\compiler\nir",
    '/imsvc', "C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\$MsvcVer\include",
    '/imsvc', "C:\Program Files (x86)\Windows Kits\10\Include\$SdkVer\ucrt",
    '/imsvc', "C:\Program Files (x86)\Windows Kits\10\Include\$SdkVer\shared",
    '/imsvc', "C:\Program Files (x86)\Windows Kits\10\Include\$SdkVer\um",
    '/imsvc', "E:\driver_from_D\MT6789__WINDRIVER\external\wdk\Include\$SdkVer\um",
    '/imsvc', "E:\driver_from_D\MT6789__WINDRIVER\external\wdk\Include\$SdkVer\shared",
    '-DNDEBUG', '-DWIN32_LEAN_AND_MEAN', '-DNOMINMAX', '-D_CRT_SECURE_NO_WARNINGS',
    '-DHAVE_WINDOWS_PLATFORM', '-DHAVE_FUNC_ATTRIBUTE_PACKED', '-D__STDC_CONSTANT_MACROS',
    '-D__STDC_FORMAT_MACROS', '-D__STDC_LIMIT_MACROS', '-DHAVE_STRUCT_TIMESPEC',
    "-Fo$obj", (Join-Path $Dir 'test_dxbc_switch.c')
)
& $ClangCl @cArgs
if ($LASTEXITCODE -ne 0) { throw "clang-cl test_dxbc_switch.c failed" }

# Link against patched x64 ShaderTGSI.c.obj + existing ShaderParse.c.obj + Debug/ShaderDump + Mesa libgallium/libnir/libcompiler/libmesa_util
$linkArgs = @(
    '/nologo', '/machine:x64', '/subsystem:console', '/force:multiple', "/out:$exe",
    "/libpath:C:\Program Files (x86)\Windows Kits\10\Lib\$SdkVer\um\x64",
    "/libpath:C:\Program Files (x86)\Windows Kits\10\Lib\$SdkVer\ucrt\x64",
    "/libpath:C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\$MsvcVer\lib\x64",
    $obj,
    'E:\driver_from_D\MT6789__WINDRIVER\windrv\mesa\build\d3d10umd-hlk-x64\ShaderTGSI.c.obj',
    "$NinjaX64\src\gallium\frontends\d3d10umd\libd3d10umd.a.p\ShaderParse.c.obj",
    "$NinjaX64\src\gallium\frontends\d3d10umd\libd3d10umd.a.p\ShaderDump.cpp.obj",
    "$NinjaX64\src\gallium\frontends\d3d10umd\libd3d10umd.a.p\Debug.cpp.obj",
    "$NinjaX64\src\gallium\auxiliary\libgallium.a",
    "$NinjaX64\src\compiler\nir\libnir.a",
    "$NinjaX64\src\compiler\libcompiler.a",
    "$NinjaX64\src\util\libmesa_util.a",
    "$NinjaX64\src\util\libmesa_util_clflush.a",
    "$NinjaX64\src\util\libmesa_util_clflushopt.a",
    "$NinjaX64\src\util\libmesa_util_simd.a",
    "$NinjaX64\src\util\blake3\libblake3.a",
    "$NinjaX64\src\c11\impl\libmesa_util_c11.a",
    "$NinjaX64\subprojects\zlib-1.3.1\libz.a",
    'D:\PORT\iOS 27\MT6789__WINDRIVER\windrv\mesa\build\runtime-x64\mali_shim_x64.lib',
    'libcmt.lib', 'libvcruntime.lib', 'libcpmt.lib', 'libucrt.lib',
    'kernel32.lib', 'ntdll.lib', 'advapi32.lib', 'user32.lib', 'gdi32.lib', 'ws2_32.lib', 'synchronization.lib'
)
& $LldLink @linkArgs
if ($LASTEXITCODE -ne 0) { throw "lld-link test_dxbc_switch.exe failed" }

& $exe @dxbcPaths
if ($LASTEXITCODE -ne 0) { throw "test_dxbc_switch.exe FAILED ($LASTEXITCODE)" }
