/* SPDX-License-Identifier: MIT */
/*
 * mali_mesa_dxil_bridge.h - Ready-to-link external Mesa dxil_to_nir -> Valhall v9
 * (bi_compile_variant) shader compiler bridge adapter.
 */
#ifndef MALI_EXP_MESA_DXIL_BRIDGE_H
#define MALI_EXP_MESA_DXIL_BRIDGE_H

#include "mali_shader_compiler.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Returns true if built with -DMALI_ENABLE_MESA_DXIL_COMPILER linked against Mesa
 * libdxil_compiler + libpanfrost_compiler; registers the callback automatically. */
bool MaliMesaDxilBridgeInit(void);

/* Returns true when an external full DXIL/NIR->Valhall backend is active. */
bool MaliMesaDxilBridgeAvailable(void);

#ifdef __cplusplus
}
#endif

#endif /* MALI_EXP_MESA_DXIL_BRIDGE_H */
