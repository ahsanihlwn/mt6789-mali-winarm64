/* SPDX-License-Identifier: MIT */
#ifndef PANFROST_WGL_H
#define PANFROST_WGL_H

#include <stdbool.h>
#include <windows.h>

struct pipe_screen;
struct pipe_context;
struct pipe_resource;
struct stw_winsys_framebuffer;

#ifdef __cplusplus
extern "C" {
#endif

struct pipe_screen *
panfrost_wgl_create_screen(HDC hDC);

bool
panfrost_wgl_get_adapter_luid(struct pipe_screen *screen,
                              HDC hDC,
                              LUID *adapter_luid);

struct stw_winsys_framebuffer *
panfrost_wgl_create_framebuffer(struct pipe_screen *screen,
                                HWND hWnd,
                                int iPixelFormat);

void
panfrost_wgl_present(struct pipe_screen *screen,
                     struct pipe_context *ctx,
                     struct pipe_resource *res,
                     HDC hDC);

#ifdef __cplusplus
}
#endif

#endif /* PANFROST_WGL_H */
