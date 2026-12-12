#ifndef PB_WPE_BACKEND_H
#define PB_WPE_BACKEND_H

#include <stdint.h>
#include <wpe/wpe.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Configure the QNX libscreen window group and viewport rectangle for a
 * libWPEBackend-playbook view backend. Call before loading a page. */
void pb_wpe_view_set_window_group(struct wpe_view_backend *backend,
                                  const char *group_name,
                                  int32_t x, int32_t y,
                                  uint32_t width, uint32_t height);

/* Update the child window position/size when the top bar or virtual keyboard
 * changes height. */
void pb_wpe_view_set_geometry(struct wpe_view_backend *backend,
                              int32_t x, int32_t y,
                              uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif

#endif /* PB_WPE_BACKEND_H */
