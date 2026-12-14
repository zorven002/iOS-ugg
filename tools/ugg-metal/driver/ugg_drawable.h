/*
 * ugg Metal: IOSurface-backed textures (CAMetalLayer drawables & CoreAnimation surfaces).
 *
 * Adapted from xiongnemo/hakios-alioth's alioth_drawable.h (MIT, Copyright (c) 2026 Darwin on
 * redwood / hakios-alioth contributors) for Xiaomi Redmi Note 5A Prime (ugg, Adreno 505 /
 * SantoniGraphics):
 *
 *   - Instead of opening a second HakiosGPU IOKit connection for kHakiosSurface (0x7e) describe,
 *     surface geometry (width, height, rowBytes, pixelFormat, planes, allocSize) is queried
 *     directly from IOSurface.framework via dlsym(RTLD_DEFAULT, ...) in this process.
 *   - Actual GPU buffer import goes through libugg.air.dylib -> freedreno -> drmPrimeFDToHandle()
 *     -> SantoniGraphics SG_GFX_IMPORT_SURFACE (0255-ugg-m3-zerocopy-display-eagl.patch).
 *   - rwd_surface_set_fence() publishes the completed/submitted fence to SG_GFX_SURFACE_FENCE
 *     for zero-copy MDP5 RGB0 scanout.
 */

#ifndef UGG_DRAWABLE_H
#define UGG_DRAWABLE_H

#include <IOKit/IOKitLib.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct rwa_device;
struct rwa_texture;

#define UGG_AIR_DYLIB_PATH "/usr/local/lib/ugg-metal/libugg.air.dylib"
#define UGG_METAL_DYLIB_PATH "/usr/local/lib/ugg-metal/libugg.metal.dylib"

struct rwd_surface {
	uint32_t surface;                 /* IOSurface ID */
	uint32_t handle;                  /* out: GPU buffer handle when taken, 0 on describe */
	uint64_t size;                    /* out: IOSurface allocation size in bytes */
	uint32_t offset, rowBytes;        /* out: byte offset of pixels and stride */
	uint32_t width, height;           /* out: dimensions in pixels */
	uint32_t pixelFormat, planes;     /* out: FourCC pixel format and plane count */
};

struct rwd_texture_shape {
	unsigned pixel_format, type, width, height, depth;
	unsigned array_length, mip_levels, sample_count, usage;
};

/* Query an IOSurface's geometry via IOSurface.framework (no kernel describe selector needed). */
int rwd_surface_describe_iosurface(void *iosurface, struct rwd_surface *surface,
				   char *why, size_t why_size);

uint32_t rwd_surface_id(void *iosurface);

int rwd_surface_fits_adreno(const struct rwd_surface *surface, unsigned bytes_per_pixel,
			    char *why, size_t why_size);

int rwd_format_of_metal(unsigned metal_pixel_format, uint32_t *fourcc,
			unsigned *bytes_per_pixel, char *why, size_t why_size);

struct rwa_texture *rwd_texture_for_surface(struct rwa_device *mesa_device, void *iosurface,
					    unsigned long plane,
					    const struct rwd_texture_shape *want,
					    struct rwd_surface *took,
					    char *why, size_t why_size);

int rwd_import_available(void);

/* Notify SantoniGraphics (SG_GFX_SURFACE_FENCE) that GPU work targeting this surface was submitted. */
void rwd_surface_set_fence(uint32_t surfaceID);

#ifdef __cplusplus
}
#endif

#endif /* UGG_DRAWABLE_H */
