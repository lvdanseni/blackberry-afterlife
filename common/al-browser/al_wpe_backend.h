#ifndef AL_WPE_BACKEND_H
#define AL_WPE_BACKEND_H

#include <stdint.h>
#include <wpe/wpe.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Set the parent libscreen window group and viewport geometry for the
 * WPEWebProcess SCREEN_CHILD_WINDOW before or after WebProcess startup. */
void al_wpe_view_set_window_group(struct wpe_view_backend *backend,
                                  const char *group_name,
                                  int32_t x, int32_t y,
                                  uint32_t width, uint32_t height);

/* Update the child window viewport position and size dynamically. */
void al_wpe_view_set_geometry(struct wpe_view_backend *backend,
                              int32_t x, int32_t y,
                              uint32_t width, uint32_t height);

/* Update child window rotation (0/90/180/270) and viewport geometry dynamically. */
void al_wpe_view_set_orientation(struct wpe_view_backend *backend,
                                 int32_t rotation,
                                 int32_t x, int32_t y,
                                 uint32_t width, uint32_t height);

#ifdef __cplusplus
}
#endif

#endif /* AL_WPE_BACKEND_H */
