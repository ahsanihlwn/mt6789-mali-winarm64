#!/usr/bin/env python3
"""Fault-inject the power helpers from MaliHw.c without touching hardware."""
import argparse
from pathlib import Path
import subprocess
import tempfile


def function(source, name):
    declaration = next(line for line in source.splitlines() if name + '(' in line
                       and line.startswith(('static ', 'VOID ')))
    start = source.index(declaration)
    return source[start:source.index('\n}', start) + 2]


parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='cc')
parser.add_argument('--source', type=Path, default=Path(__file__).resolve().parents[1] / 'src/MaliHw.c')
parser.add_argument('--emit-c', type=Path, help='Emit the same harness for an ARM64 WinPE build')
args = parser.parse_args()
source = args.source.read_text(encoding='utf-8')
helpers = ['MaliGpuSoftReset', 'MaliPollReg', 'MaliPollMfgOn', 'MaliPollMfgOff',
           'MaliPowerDomainOn', 'MaliPowerDomainOff', 'MaliPowerCores', 'MaliHwGetPwrStatus']
if 'static BOOLEAN MaliPowerStatusMatches(' in source:
    helpers.insert(0, 'MaliPowerStatusMatches')

fixture = r'''
#include <stddef.h>
#include <stdint.h>
#ifdef POWER_FIXTURE_WINPE
__declspec(dllimport) void ExitProcess(uint32_t code);
__declspec(dllimport) void *GetStdHandle(uint32_t kind);
__declspec(dllimport) int WriteFile(void *handle, const void *data, uint32_t bytes,
                                   uint32_t *written, void *overlapped);

void *memset(void *destination, int value, size_t count)
{
    unsigned char *bytes = destination;
    for (size_t i = 0; i < count; ++i)
        bytes[i] = (unsigned char)value;
    return destination;
}

void *memcpy(void *destination, const void *source, size_t count)
{
    unsigned char *out = destination;
    const unsigned char *in = source;
    for (size_t i = 0; i < count; ++i)
        out[i] = in[i];
    return destination;
}
#else
#include <stdio.h>
#include <string.h>
#endif

static void Print(const char *text, size_t count)
{
#ifdef POWER_FIXTURE_WINPE
    uint32_t written;
    WriteFile(GetStdHandle((uint32_t)-11), text, (uint32_t)count, &written, 0);
#else
    fwrite(text, 1, count, stdout);
#endif
}

#ifndef _In_
#define _In_
#endif
#ifndef _Out_
#define _Out_
#endif
#define TRUE 1
#define FALSE 0
#define MAXULONG UINT32_MAX
#define MALI_POLL_ITERATIONS 2u
#define MALI_POLL_DELAY_US 10u
#define MTK_REGION_GPU 0u
#define MTK_REGION_SLEEP 1u
#define MALI_GPU_ID 0u
#define MALI_GPU_IRQ_CLEAR 0x24u
#define MALI_GPU_COMMAND 0x30u
#define MALI_GPU_IRQ_RAWSTAT 0x20u
#define MALI_RESET_COMPLETED (1u << 8)
#define MALI_GPU_CMD_SOFT_RESET 1u
#define MTK_SPM_PWR_CLK_DIS_BIT (1u << 4)
#define MTK_SPM_PWR_ON_2ND_BIT (1u << 3)
#define MTK_SPM_PWR_ON_BIT (1u << 2)
#define MTK_SPM_PWR_ISO_BIT (1u << 1)
#define MTK_SPM_PWR_RST_B_BIT 1u
#define STATUS_SUCCESS 0
#define STATUS_IO_TIMEOUT (-1)
#define STATUS_IO_DEVICE_ERROR (-2)
#define RtlZeroMemory(p,n) memset(p, 0, n)
#define DbgPrintEx(...) ((void)0)

typedef uint32_t ULONG;
typedef int BOOLEAN;
typedef int NTSTATUS;
typedef void VOID;
typedef struct {
    ULONG StaMask, CtlOfs, SramPdnBit, SramPdnAckBit;
} MTK_GPU_PWR_DOMAIN;
typedef struct {
    ULONG PwrStatusOfs, PwrStatus2ndOfs, MfgPwrMask;
    ULONG ShaderPwrOnOfs, ShaderPwrOffOfs, ShaderPresentOfs, ShaderReadyOfs;
    ULONG TilerPresentOfs, TilerPwrOnOfs, L2PresentOfs, L2PwrOnOfs;
    const char *Name;
} MTK_GPU_SOC_DESC;
typedef struct {
    ULONG RawPwrStatus, RawPwrStatus2nd, MfgMaskExpected, MfgMaskActual, Powered;
} MALI_KMD_PWR_STATUS;
typedef struct {
    const MTK_GPU_SOC_DESC *Soc;
    ULONG Reg[2][0x1000 / 4], ReadsBeforeLoseControl, Writes;
} MALI_KMD_DEVICE, *PMALI_KMD_DEVICE;

static const MTK_GPU_PWR_DOMAIN domain = {4, 0x308, 1u << 8, 1u << 12};
static const MTK_GPU_SOC_DESC soc = {
    .PwrStatusOfs = 0x16c, .PwrStatus2ndOfs = 0x170, .MfgPwrMask = 4,
    .ShaderPwrOnOfs = 0x180, .ShaderPwrOffOfs = 0x1c0,
    .ShaderPresentOfs = 0x100, .ShaderReadyOfs = 0x140, .Name = "MT6789"
};

static void KeStallExecutionProcessor(ULONG delay) { (void)delay; }

static ULONG MaliReadRegion(PMALI_KMD_DEVICE ctx, ULONG region, ULONG offset) {
    if (region == MTK_REGION_SLEEP && offset == domain.CtlOfs && ctx->ReadsBeforeLoseControl &&
        --ctx->ReadsBeforeLoseControl == 0) {
        ctx->Reg[region][offset / 4] = MAXULONG;
    }
    return ctx->Reg[region][offset / 4];
}

static void MaliWriteRegion(PMALI_KMD_DEVICE ctx, ULONG region, ULONG offset, ULONG value) {
    ++ctx->Writes;
    if (region == MTK_REGION_SLEEP && offset == domain.CtlOfs && (value & domain.SramPdnBit))
        value |= domain.SramPdnAckBit;
    ctx->Reg[region][offset / 4] = value;
}

''' + '\n\n'.join(function(source, name) for name in helpers) + r'''

static unsigned failures;
#define PRINT(message) Print(message, sizeof(message) - 1)
#define CHECK(test) do { if (!(test)) { PRINT("FAIL: " #test "\n"); ++failures; } } while (0)

static int TestPowerReadback(void) {
    static MALI_KMD_DEVICE ctx = {.Soc = &soc};
    ULONG *spm = ctx.Reg[MTK_REGION_SLEEP], *gpu = ctx.Reg[MTK_REGION_GPU];
    MALI_KMD_PWR_STATUS status;

    spm[soc.PwrStatusOfs / 4] = MAXULONG;
    spm[soc.PwrStatus2ndOfs / 4] = domain.StaMask;
    CHECK(!MaliPollReg(&ctx, MTK_REGION_SLEEP, soc.PwrStatusOfs, domain.StaMask, domain.StaMask));
    CHECK(!MaliPollMfgOn(&ctx, domain.StaMask));
    CHECK(!MaliPollMfgOff(&ctx, domain.StaMask));
    MaliHwGetPwrStatus(&ctx, &status);
    CHECK(!status.Powered && status.RawPwrStatus == MAXULONG);

    spm[soc.PwrStatusOfs / 4] = domain.StaMask;
    spm[domain.CtlOfs / 4] = MAXULONG;
    CHECK(MaliPowerDomainOn(&ctx, &domain) == STATUS_IO_DEVICE_ERROR && ctx.Writes == 0);
    spm[soc.PwrStatusOfs / 4] = spm[soc.PwrStatus2ndOfs / 4] = 0;
    spm[domain.CtlOfs / 4] = MAXULONG;
    ctx.Writes = 0;
    CHECK(MaliPowerDomainOff(&ctx, &domain) == STATUS_IO_DEVICE_ERROR && ctx.Writes == 0);

    ctx.Writes = 0;
    ctx.ReadsBeforeLoseControl = 2;
    spm[domain.CtlOfs / 4] = MTK_SPM_PWR_ON_BIT | MTK_SPM_PWR_ON_2ND_BIT;
    CHECK(MaliPowerDomainOff(&ctx, &domain) == STATUS_IO_DEVICE_ERROR && ctx.Writes == 5);
    spm[domain.CtlOfs / 4] = MTK_SPM_PWR_ON_BIT | MTK_SPM_PWR_ON_2ND_BIT;
    CHECK(MaliPowerDomainOff(&ctx, &domain) == STATUS_SUCCESS);
    spm[soc.PwrStatusOfs / 4] = spm[soc.PwrStatus2ndOfs / 4] = domain.StaMask;
    spm[domain.CtlOfs / 4] = 0;
    CHECK(MaliPowerDomainOn(&ctx, &domain) == STATUS_SUCCESS);

    ctx.Writes = 0;
    gpu[MALI_GPU_ID / 4] = MAXULONG;
    gpu[MALI_GPU_IRQ_RAWSTAT / 4] = MALI_RESET_COMPLETED;
    CHECK(MaliGpuSoftReset(&ctx) == STATUS_IO_DEVICE_ERROR && ctx.Writes == 0);
    gpu[MALI_GPU_ID / 4] = 0x90930010u;
    CHECK(MaliGpuSoftReset(&ctx) == STATUS_SUCCESS);
    ctx.Writes = 0;
    gpu[soc.ShaderPresentOfs / 4] = MAXULONG;
    CHECK(MaliPowerCores(&ctx, TRUE) == STATUS_IO_DEVICE_ERROR && ctx.Writes == 0);
    gpu[soc.ShaderPresentOfs / 4] = gpu[soc.ShaderReadyOfs / 4] = 5;
    CHECK(MaliPowerCores(&ctx, TRUE) == STATUS_SUCCESS && gpu[soc.ShaderPwrOnOfs / 4] == 5);

    if (failures == 0)
        PRINT("Mali power readback cases passed\n");
    return failures ? 1 : 0;
}

#ifdef POWER_FIXTURE_WINPE
void mainCRTStartup(void) { ExitProcess((uint32_t)TestPowerReadback()); }
#else
int main(void) { return TestPowerReadback(); }
#endif
'''

if args.emit_c:
    with args.emit_c.open('x', encoding='ascii') as output:
        output.write(fixture)
    raise SystemExit(0)

with tempfile.TemporaryDirectory(prefix='mali-power-readback-') as temp:
    root = Path(temp)
    harness = root / 'power.c'
    executable = root / 'power'
    harness.write_text(fixture, encoding='utf-8')
    subprocess.run([args.cc, '-std=c11', '-Wall', '-Wextra', '-Werror',
                    str(harness), '-o', str(executable)], check=True)
    raise SystemExit(subprocess.run([str(executable)], check=False).returncode)
