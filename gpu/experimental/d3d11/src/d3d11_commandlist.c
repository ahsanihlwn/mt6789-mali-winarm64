/* SPDX-License-Identifier: MIT */
/*
 * d3d11_commandlist.c - Deferred Context recording & Command List replay/recycle.
 */
#include "d3d11_modules.h"
#include <stdlib.h>
#include <string.h>

VOID MaliD3D11RecordDeferredOp(MaliD3D11Device *dc, const MaliD3D11DeferredOp *op)
{
    if (!dc || !dc->is_deferred || !dc->deferred_ops || !op)
        return;
    if (dc->deferred_count < D3D11_MALI_MAX_DEFERRED_OPS)
        dc->deferred_ops[dc->deferred_count++] = *op;
}

VOID APIENTRY MaliD3D11CheckDeferredContextHandleSizes(D3D10DDI_HDEVICE h, UINT *pCount, D3D11DDI_HANDLESIZE *pSizes)
{
    (void)h; (void)pSizes;
    if (pCount)
        *pCount = 0u; /* Zero extra per-handle deferred proxy storage needed */
}

SIZE_T APIENTRY MaliD3D11CalcDeferredContextHandleSize(D3D10DDI_HDEVICE h, D3D11DDI_HANDLETYPE Type, VOID *pObj)
{
    (void)h; (void)Type; (void)pObj;
    return 0u;
}

SIZE_T APIENTRY MaliD3D11CalcPrivateDeferredContextSize(D3D10DDI_HDEVICE h, const D3D11DDIARG_CALCPRIVATEDEFERREDCONTEXTSIZE *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D11Device);
}

VOID APIENTRY MaliD3D11CreateDeferredContext(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEDEFERREDCONTEXT *p)
{
    MaliD3D11Device *ic = D3D11CastDevice(h);
    if (!ic || !p || !p->hDrvContext.pDrvPrivate)
        return;

    MaliD3D11Device *dc = D3D11CastDevice(p->hDrvContext);
    memset(dc, 0, sizeof(*dc));
    dc->adapter = ic->adapter;
    dc->bridge = ic->bridge;
    dc->parent_immediate = ic;
    dc->is_deferred = true;
    dc->rt_core_layer = p->hRTCoreLayer;
    dc->interface_version = ic->interface_version;
    dc->runtime_version = ic->runtime_version;
    if (p->p11UMCallbacks)
        dc->um_callbacks = *p->p11UMCallbacks;

    dc->deferred_ops = (MaliD3D11DeferredOp *)calloc(D3D11_MALI_MAX_DEFERRED_OPS, sizeof(*dc->deferred_ops));
    if (!dc->deferred_ops) {
        D3D11SetDeviceError(ic, E_OUTOFMEMORY);
        return;
    }

    const bool is_11_1 = (ic->interface_version == D3D11_1_DDI_INTERFACE_VERSION) ||
                         (ic->interface_version == D3DWDDM1_3_DDI_INTERFACE_VERSION) ||
                         (ic->interface_version == D3DWDDM2_0_DDI_INTERFACE_VERSION);
    if (is_11_1 && p->p11_1ContextFuncs)
        MaliD3D11PopulateFuncs11_1(p->p11_1ContextFuncs);
    else if (p->p11ContextFuncs)
        MaliD3D11PopulateFuncs11_0(p->p11ContextFuncs);
}

HRESULT APIENTRY MaliD3D11RecycleCreateDeferredContext(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATEDEFERREDCONTEXT *p)
{
    MaliD3D11CreateDeferredContext(h, p);
    return S_OK;
}

VOID APIENTRY MaliD3D11AbandonCommandList(D3D10DDI_HDEVICE h)
{
    MaliD3D11Device *dc = D3D11CastDevice(h);
    if (dc && dc->is_deferred)
        dc->deferred_count = 0u;
}

SIZE_T APIENTRY MaliD3D11CalcPrivateCommandListSize(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATECOMMANDLIST *p)
{
    (void)h; (void)p;
    return sizeof(MaliD3D11CommandList);
}

VOID APIENTRY MaliD3D11CreateCommandList(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATECOMMANDLIST *p,
                                         D3D11DDI_HCOMMANDLIST hCL, D3D11DDI_HRTCOMMANDLIST hRTCL)
{
    (void)h; (void)hRTCL;
    MaliD3D11CommandList *cl = (MaliD3D11CommandList *)hCL.pDrvPrivate;
    if (!cl || !p)
        return;
    memset(cl, 0, sizeof(*cl));

    MaliD3D11Device *dc = D3D11CastDevice(p->hDeferredContext);
    if (dc && dc->is_deferred && dc->deferred_ops && dc->deferred_count > 0u) {
        cl->ops = (MaliD3D11DeferredOp *)malloc(dc->deferred_count * sizeof(*cl->ops));
        if (cl->ops) {
            memcpy(cl->ops, dc->deferred_ops, dc->deferred_count * sizeof(*cl->ops));
            cl->op_count = dc->deferred_count;
        }
        dc->deferred_count = 0u;
    }
}

HRESULT APIENTRY MaliD3D11RecycleCreateCommandList(D3D10DDI_HDEVICE h, const D3D11DDIARG_CREATECOMMANDLIST *p,
                                                   D3D11DDI_HCOMMANDLIST hCL, D3D11DDI_HRTCOMMANDLIST hRTCL)
{
    MaliD3D11CreateCommandList(h, p, hCL, hRTCL);
    return S_OK;
}

VOID APIENTRY MaliD3D11RecycleCommandList(D3D10DDI_HDEVICE h, D3D11DDI_HCOMMANDLIST hCL)
{
    (void)h;
    MaliD3D11CommandList *cl = (MaliD3D11CommandList *)hCL.pDrvPrivate;
    if (cl)
        cl->recycled = true;
}

VOID APIENTRY MaliD3D11DestroyCommandList(D3D10DDI_HDEVICE h, D3D11DDI_HCOMMANDLIST hCL)
{
    (void)h;
    MaliD3D11CommandList *cl = (MaliD3D11CommandList *)hCL.pDrvPrivate;
    if (!cl)
        return;
    free(cl->ops);
    memset(cl, 0, sizeof(*cl));
}

VOID APIENTRY MaliD3D11CommandListExecute(D3D10DDI_HDEVICE h, D3D11DDI_HCOMMANDLIST hCL)
{
    MaliD3D11Device *ic = D3D11CastDevice(h);
    MaliD3D11CommandList *cl = (MaliD3D11CommandList *)hCL.pDrvPrivate;
    if (!ic || ic->is_deferred || !cl)
        return;

    for (uint32_t i = 0; i < cl->op_count; ++i) {
        const MaliD3D11DeferredOp *op = &cl->ops[i];
        switch (op->kind) {
        case MALI_D3D11_OP_DRAW:
            MaliD3D11DrawInstanced(h, op->a, op->b, 0u, 0u);
            break;
        case MALI_D3D11_OP_DISPATCH:
            MaliD3D11Dispatch(h, op->a, op->b, op->c);
            break;
        case MALI_D3D11_OP_CLEAR_RTV: {
            D3D10DDI_HRENDERTARGETVIEW rtv = { op->target };
            FLOAT c[4] = { op->rgba[0], op->rgba[1], op->rgba[2], op->rgba[3] };
            MaliD3D11ClearRtv(h, rtv, c);
            break;
        }
        case MALI_D3D11_OP_CLEAR_UAV_UINT: {
            D3D11DDI_HUNORDEREDACCESSVIEW uav = { op->target };
            MaliD3D11ClearUavUint(h, uav, op->uval);
            break;
        }
        default:
            break;
        }
    }
    ic->cmdlist_exec_count++;
}
