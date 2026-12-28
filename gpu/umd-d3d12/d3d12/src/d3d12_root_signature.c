/* SPDX-License-Identifier: MIT */
/*
 * d3d12_root_signature.c - D3D12 Root Signature parameter/range/sampler layout.
 */
#include "d3d12_modules.h"
#include <stdlib.h>
#include <string.h>

SIZE_T APIENTRY MaliD3D12CalcPrivateRootSignatureSize(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 *pDesc)
{
    (void)hDevice;
    (void)pDesc;
    return sizeof(MaliD3D12RootSignature);
}

HRESULT APIENTRY MaliD3D12CreateRootSignature(
    D3D12DDI_HDEVICE hDevice, CONST D3D12DDIARG_CREATE_ROOT_SIGNATURE_0001 *pDesc,
    D3D12DDI_HROOTSIGNATURE hRootSig)
{
    MaliD3D12Device *dev = (MaliD3D12Device *)hDevice.pDrvPrivate;
    MaliD3D12RootSignature *rs = (MaliD3D12RootSignature *)hRootSig.pDrvPrivate;
    if (!dev || !pDesc || !pDesc->pRootSignature || !rs)
        return E_INVALIDARG;

    const D3D12DDI_ROOT_SIGNATURE *src = pDesc->pRootSignature;
    memset(rs, 0, sizeof(*rs));
    rs->dev       = dev;
    rs->flags     = src->Flags;
    rs->node_mask = pDesc->NodeMask;

    if (src->NumParameters > 0u && src->pRootParameters) {
        rs->params = (MaliD3D12RootParamCopy *)calloc(src->NumParameters, sizeof(MaliD3D12RootParamCopy));
        if (!rs->params)
            return E_OUTOFMEMORY;
        rs->num_params = src->NumParameters;

        for (UINT i = 0; i < src->NumParameters; ++i) {
            const D3D12DDI_ROOT_PARAMETER *p = &src->pRootParameters[i];
            rs->params[i].type       = p->ParameterType;
            rs->params[i].visibility = p->ShaderVisibility;
            if (p->ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
                if (p->DescriptorTable.NumDescriptorRanges > 0u && p->DescriptorTable.pDescriptorRanges) {
                    rs->params[i].ranges = (D3D12DDI_DESCRIPTOR_RANGE *)calloc(
                        p->DescriptorTable.NumDescriptorRanges, sizeof(D3D12DDI_DESCRIPTOR_RANGE));
                    if (!rs->params[i].ranges) {
                        MaliD3D12DestroyRootSignature(hDevice, hRootSig);
                        return E_OUTOFMEMORY;
                    }
                    memcpy(rs->params[i].ranges, p->DescriptorTable.pDescriptorRanges,
                           p->DescriptorTable.NumDescriptorRanges * sizeof(D3D12DDI_DESCRIPTOR_RANGE));
                    rs->params[i].num_ranges = p->DescriptorTable.NumDescriptorRanges;
                }
            } else if (p->ParameterType == D3D12DDI_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
                rs->params[i].constants = p->Constants;
            } else {
                rs->params[i].descriptor = p->Descriptor;
            }
        }
    }

    if (src->NumStaticSamplers > 0u && src->pStaticSamplers) {
        rs->static_samplers = (D3D12DDI_STATIC_SAMPLER *)calloc(
            src->NumStaticSamplers, sizeof(D3D12DDI_STATIC_SAMPLER));
        if (!rs->static_samplers) {
            MaliD3D12DestroyRootSignature(hDevice, hRootSig);
            return E_OUTOFMEMORY;
        }
        memcpy(rs->static_samplers, src->pStaticSamplers,
               src->NumStaticSamplers * sizeof(D3D12DDI_STATIC_SAMPLER));
        rs->num_static_samplers = src->NumStaticSamplers;
    }

    return S_OK;
}

VOID APIENTRY MaliD3D12DestroyRootSignature(
    D3D12DDI_HDEVICE hDevice, D3D12DDI_HROOTSIGNATURE hRootSig)
{
    MaliD3D12RootSignature *rs = (MaliD3D12RootSignature *)hRootSig.pDrvPrivate;
    (void)hDevice;
    if (!rs)
        return;
    if (rs->params) {
        for (UINT i = 0; i < rs->num_params; ++i)
            free(rs->params[i].ranges);
        free(rs->params);
    }
    free(rs->static_samplers);
    memset(rs, 0, sizeof(*rs));
}
