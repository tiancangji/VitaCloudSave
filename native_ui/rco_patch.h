#ifndef VCS_RCO_PATCH_H
#define VCS_RCO_PATCH_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Reads Sony's read-only vs0:vsh/online_storage/online_storage_plugin.rco on-device,
 * clones the Upload/Download button style with a vertically flipped 40x66 downward arrow
 * GIM texture, and caches the result at ux0:data/VitaCloudSave/online_storage_patched.rco.
 * Returns 1 and writes the patched path to out_path on success, or 0 (writing vs0: fallback).
 */
int vcs_ensure_patched_rco(char *out_path, size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* VCS_RCO_PATCH_H */
