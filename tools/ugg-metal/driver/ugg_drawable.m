/*
 * ugg Metal: IOSurface-backed textures over SantoniGraphics / Adreno 505.
 *
 * Adapted from xiongnemo/hakios-alioth's alioth_drawable.m (MIT, Copyright (c) 2026 Darwin on
 * redwood / hakios-alioth contributors).
 *
 * Key ugg adaptation:
 *   1. No second IOKit user-client open: SantoniGraphics enforces one client token per process
 *      via tools/santoni-graphics/drm.c, already opened by libugg.air.dylib.
 *   2. Surface metadata (width, height, bytesPerRow, pixelFormat, planeCount, allocSize) is
 *      read directly from IOSurface.framework via dlsym(RTLD_DEFAULT, ...), avoiding any hard
 *      link dependency on IOSurface.framework and avoiding HakiosGPU's 0x7e describe ioctl.
 *   3. Surface import calls rwa_texture_from_surface() in libugg.air.dylib, which flows through
 *      freedreno -> drmPrimeFDToHandle() -> SG_GFX_IMPORT_SURFACE (patch 0255).
 *   4. Present/fence notification calls ugg_gpu_surface_fence() in libugg.air.dylib ->
 *      SG_GFX_SURFACE_FENCE for zero-copy MDP5 RGB0 directPresent().
 */

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <dlfcn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include "ugg_drawable.h"

static void
rwd_say(char *why, size_t why_size, const char *format, ...)
{
	va_list arguments;

	if (why == NULL || why_size == 0) {
		return;
	}
	va_start(arguments, format);
	vsnprintf(why, why_size, format, arguments);
	va_end(arguments);
}

static void *
rwd_air_handle(void)
{
	static void *library;
	static int looked;

	if (!looked) {
		library = dlopen(UGG_AIR_DYLIB_PATH, RTLD_NOW | RTLD_NOLOAD);
		looked = 1;
	}
	return library;
}

uint32_t
rwd_surface_id(void *iosurface)
{
	static uint32_t (*get_id)(void *);
	static int looked;

	if (iosurface == NULL) {
		return 0;
	}
	if (!looked) {
		*(void **)&get_id = dlsym(RTLD_DEFAULT, "IOSurfaceGetID");
		looked = 1;
		if (get_id == NULL) {
			printf("uggdrawable: this process has no IOSurfaceGetID\n");
		}
	}
	return get_id != NULL ? get_id(iosurface) : 0;
}

int
rwd_surface_describe_iosurface(void *iosurface, struct rwd_surface *surface,
			       char *why, size_t why_size)
{
	static uint32_t (*get_id)(void *);
	static size_t (*get_width)(void *);
	static size_t (*get_height)(void *);
	static size_t (*get_bpr)(void *);
	static size_t (*get_alloc)(void *);
	static size_t (*get_planes)(void *);
	static uint32_t (*get_pf)(void *);
	static int looked;

	if (iosurface == NULL || surface == NULL) {
		rwd_say(why, why_size, "rwd_surface_describe_iosurface needs an IOSurface and output struct");
		return -1;
	}
	if (!looked) {
		*(void **)&get_id     = dlsym(RTLD_DEFAULT, "IOSurfaceGetID");
		*(void **)&get_width  = dlsym(RTLD_DEFAULT, "IOSurfaceGetWidth");
		*(void **)&get_height = dlsym(RTLD_DEFAULT, "IOSurfaceGetHeight");
		*(void **)&get_bpr    = dlsym(RTLD_DEFAULT, "IOSurfaceGetBytesPerRow");
		*(void **)&get_alloc  = dlsym(RTLD_DEFAULT, "IOSurfaceGetAllocSize");
		*(void **)&get_planes = dlsym(RTLD_DEFAULT, "IOSurfaceGetPlaneCount");
		*(void **)&get_pf     = dlsym(RTLD_DEFAULT, "IOSurfaceGetPixelFormat");
		looked = 1;
	}
	if (get_id == NULL || get_width == NULL || get_height == NULL ||
	    get_bpr == NULL || get_alloc == NULL || get_pf == NULL) {
		rwd_say(why, why_size, "IOSurface.framework symbols are missing in this process");
		return -1;
	}
	memset(surface, 0, sizeof(*surface));
	surface->surface     = get_id(iosurface);
	surface->handle      = 0;
	surface->offset      = 0;
	surface->width       = (uint32_t)get_width(iosurface);
	surface->height      = (uint32_t)get_height(iosurface);
	surface->rowBytes    = (uint32_t)get_bpr(iosurface);
	surface->size        = (uint64_t)get_alloc(iosurface);
	surface->pixelFormat = get_pf(iosurface);
	surface->planes      = get_planes ? (uint32_t)get_planes(iosurface) : 0;
	if (surface->surface == 0) {
		rwd_say(why, why_size, "IOSurface has ID 0 (not shareable)");
		return -1;
	}
	return 0;
}

struct rwd_plane {
	uint64_t offset;
	uint32_t row_bytes, width, height, element_bytes;
};

static int
rwd_surface_plane(void *iosurface, unsigned long plane, struct rwd_plane *out)
{
	static size_t (*count)(void *), (*row)(void *, size_t), (*width)(void *, size_t), (*height)(void *, size_t),
	    (*element)(void *, size_t);
	static void *(*base)(void *), *(*plane_base)(void *, size_t);
	static int looked;

	if (!looked) {
		*(void **)&count = dlsym(RTLD_DEFAULT, "IOSurfaceGetPlaneCount");
		*(void **)&row = dlsym(RTLD_DEFAULT, "IOSurfaceGetBytesPerRowOfPlane");
		*(void **)&width = dlsym(RTLD_DEFAULT, "IOSurfaceGetWidthOfPlane");
		*(void **)&height = dlsym(RTLD_DEFAULT, "IOSurfaceGetHeightOfPlane");
		*(void **)&element = dlsym(RTLD_DEFAULT, "IOSurfaceGetBytesPerElementOfPlane");
		*(void **)&base = dlsym(RTLD_DEFAULT, "IOSurfaceGetBaseAddress");
		*(void **)&plane_base = dlsym(RTLD_DEFAULT, "IOSurfaceGetBaseAddressOfPlane");
		looked = 1;
	}
	if (count == NULL || row == NULL || width == NULL || height == NULL || element == NULL || base == NULL ||
	    plane_base == NULL || iosurface == NULL || plane >= count(iosurface)) {
		return -1;
	}
	uint8_t *first = base(iosurface), *at = plane_base(iosurface, plane);

	if (first == NULL || at == NULL || at < first) {
		return -1;
	}
	out->offset = (uint64_t)(at - first);
	out->row_bytes = (uint32_t)row(iosurface, plane);
	out->width = (uint32_t)width(iosurface, plane);
	out->height = (uint32_t)height(iosurface, plane);
	out->element_bytes = (uint32_t)element(iosurface, plane);
	return 0;
}

static unsigned
rwd_plane_format_bytes(unsigned metal)
{
	switch (metal) {
	case 1:  case 10: case 11: case 12: case 13: return 1;
	case 20: case 22: case 23: case 30: case 31: case 32: case 33: return 2;
	case 60: case 62: case 63: return 4;
	default: return 0;
	}
}

int
rwd_surface_fits_adreno(const struct rwd_surface *surface, unsigned bytes_per_pixel,
			char *why, size_t why_size)
{
	/* Adreno 505 / 0255 linear scanout requires 64-byte row alignment */
	const unsigned align = 64;
	uint64_t least;

	if (surface == NULL || bytes_per_pixel == 0) {
		rwd_say(why, why_size, "rwd_surface_fits_adreno needs a surface and a pixel size");
		return -1;
	}
	if (surface->planes > 1) {
		rwd_say(why, why_size, "surface %u has %u planes; single-plane import only",
		    surface->surface, surface->planes);
		return -1;
	}
	least = (uint64_t)surface->width * bytes_per_pixel;
	if (surface->rowBytes < least) {
		rwd_say(why, why_size, "surface %u has %u bytes a row, and %ux%u pixels of %u "
		    "bytes need at least %llu", surface->surface, surface->rowBytes,
		    surface->width, surface->height, bytes_per_pixel,
		    (unsigned long long)least);
		return -1;
	}
	if (surface->rowBytes % align != 0) {
		rwd_say(why, why_size, "surface %u has %u bytes a row, not a multiple of %u",
		    surface->surface, surface->rowBytes, align);
		return -1;
	}
	if (surface->size < (uint64_t)surface->rowBytes * surface->height + surface->offset) {
		rwd_say(why, why_size, "surface %u is %llu bytes, and %u rows of %u bytes from "
		    "offset %u need %llu", surface->surface, (unsigned long long)surface->size,
		    surface->height, surface->rowBytes, surface->offset,
		    (unsigned long long)((uint64_t)surface->rowBytes * surface->height +
		    surface->offset));
		return -1;
	}
	return 0;
}

struct rwd_format {
	unsigned metal;
	uint32_t fourcc;
	unsigned bytes_per_pixel;
	int substituted;
	const char *name;
};

static const struct rwd_format rwd_formats[] = {
	{  10, 'A008', 1, 0, "MTLPixelFormatR8Unorm" },
	{  11, 'A008', 1, 0, "MTLPixelFormatR8Unorm_sRGB" },
	{  70, 'RGBA', 4, 0, "MTLPixelFormatRGBA8Unorm" },
	{  71, 'RGBA', 4, 0, "MTLPixelFormatRGBA8Unorm_sRGB" },
	{  80, 'BGRA', 4, 0, "MTLPixelFormatBGRA8Unorm" },
	{  81, 'BGRA', 4, 0, "MTLPixelFormatBGRA8Unorm_sRGB" },
	{  90, 'R10k', 4, 0, "a ten-bit RGB format" },
	{  94, 'l10r', 4, 1, "a ten-bit RGB format" },
	{ 115, 'RGhA', 8, 0, "MTLPixelFormatRGBA16Float" },
	{ 550, 'b3a8', 4, 1, "a ten-bit XR format" },
	{ 551, 'b3a8', 4, 1, "a ten-bit XR format" },
	{ 552, 'w40a', 4, 1, "a ten-bit XR format" },
	{ 553, 'w40a', 4, 1, "a ten-bit XR format" },
	{ 554, 'w30r', 4, 1, "a ten-bit XR format" },
	{ 555, 'w30r', 4, 1, "a ten-bit XR format" },
};

int
rwd_format_of_metal(unsigned metal_pixel_format, uint32_t *fourcc, unsigned *bytes_per_pixel,
		    char *why, size_t why_size)
{
	for (size_t i = 0; i < sizeof(rwd_formats) / sizeof(rwd_formats[0]); i++) {
		const struct rwd_format *f = &rwd_formats[i];

		if (f->metal != metal_pixel_format) {
			continue;
		}
		if (f->substituted) {
			rwd_say(why, why_size, "pixel format %u is %s ('%c%c%c%c'), refused for direct "
			    "linear IOSurface import on Adreno 505", metal_pixel_format, f->name,
			    (char)(f->fourcc >> 24), (char)(f->fourcc >> 16),
			    (char)(f->fourcc >> 8), (char)f->fourcc);
			return -1;
		}
		if (fourcc != NULL) {
			*fourcc = f->fourcc;
		}
		if (bytes_per_pixel != NULL) {
			*bytes_per_pixel = f->bytes_per_pixel;
		}
		return 0;
	}
	if (metal_pixel_format >= 500 && metal_pixel_format <= 629) {
		rwd_say(why, why_size, "pixel format %u is two-plane YCbCr; refused for single-plane import",
		    metal_pixel_format);
		return -1;
	}
	rwd_say(why, why_size, "pixel format %u is not supported for linear IOSurface import",
	    metal_pixel_format);
	return -1;
}

typedef struct rwa_texture *(*rwd_import_call)(struct rwa_device *device,
					       const struct rwd_texture_shape *shape,
					       int surface_id, unsigned offset,
					       unsigned row_bytes, char *why, size_t why_size);

static rwd_import_call
rwd_import(void)
{
	static rwd_import_call import;
	static int looked;

	if (!looked) {
		void *library = rwd_air_handle();

		looked = 1;
		if (library != NULL) {
			*(void **)&import = dlsym(library, "rwa_texture_from_surface");
		}
		printf("uggdrawable: libugg.air %s, rwa_texture_from_surface %s\n",
		    library != NULL ? "loaded" : "not loaded",
		    import != NULL ? "found" : "missing");
	}
	return import;
}

int
rwd_import_available(void)
{
	return rwd_import() != NULL;
}

void
rwd_surface_set_fence(uint32_t surfaceID)
{
	static bool (*set_fence)(uint32_t);
	static int looked;

	if (surfaceID == 0) {
		return;
	}
	if (!looked) {
		void *library = rwd_air_handle();
		if (library != NULL) {
			*(void **)&set_fence = dlsym(library, "ugg_gpu_surface_fence");
		}
		looked = 1;
	}
	if (set_fence != NULL) {
		(void)set_fence(surfaceID);
	}
}

static void
rwd_padded_note(uint32_t id, unsigned width, unsigned height, const struct rwd_texture_shape *want)
{
	static int told;

	if ((want->width != width || want->height != height) && !__atomic_exchange_n(&told, 1, __ATOMIC_RELAXED)) {
		printf("uggdrawable: %ux%u texture over top-left of surface %u (%ux%u, MTLPixelFormat %u)\n",
		    want->width, want->height, id, width, height, want->pixel_format);
	}
}

struct rwa_texture *
rwd_texture_for_surface(struct rwa_device *mesa_device, void *iosurface, unsigned long plane,
			const struct rwd_texture_shape *want, struct rwd_surface *took,
			char *why, size_t why_size)
{
	struct rwd_surface surface;
	rwd_import_call import;
	struct rwa_texture *texture;
	unsigned bytes_per_pixel = 0;
	uint32_t fourcc = 0, id;

	if (took != NULL) {
		memset(took, 0, sizeof(*took));
	}
	if (mesa_device == NULL || want == NULL) {
		rwd_say(why, why_size, "a drawable's texture needs the compiler library's device and shape");
		return NULL;
	}
	struct rwd_plane pl;
	int planar = rwd_surface_plane(iosurface, plane, &pl) == 0;

	if (plane != 0 && !planar) {
		rwd_say(why, why_size, "plane %lu of a surface with no such plane was asked for", plane);
		return NULL;
	}
	if (rwd_surface_describe_iosurface(iosurface, &surface, why, why_size) != 0) {
		return NULL;
	}
	id = surface.surface;

	if (planar) {
		unsigned bpp = rwd_plane_format_bytes(want->pixel_format);

		if (bpp == 0 || bpp != pl.element_bytes) {
			rwd_say(why, why_size, "plane %lu of surface %u has %u-byte elements, Metal format %u mismatches",
			    plane, id, pl.element_bytes, want->pixel_format);
			return NULL;
		}
		if (want->width > pl.width || want->height > pl.height) {
			rwd_say(why, why_size, "plane %lu of surface %u is %ux%u, descriptor asks %ux%u",
			    plane, id, pl.width, pl.height, want->width, want->height);
			return NULL;
		}
		rwd_padded_note(id, pl.width, pl.height, want);
		if (pl.row_bytes % 64 != 0 || pl.row_bytes < pl.width * bpp) {
			rwd_say(why, why_size, "plane %lu of surface %u stride %u not 64-byte aligned (min %u)",
			    plane, id, pl.row_bytes, pl.width * bpp);
			return NULL;
		}
		if ((uint64_t)surface.offset + pl.offset + (uint64_t)pl.row_bytes * pl.height > surface.size) {
			rwd_say(why, why_size, "plane %lu of surface %u exceeds allocSize %llu",
			    plane, id, (unsigned long long)surface.size);
			return NULL;
		}
		import = rwd_import();
		if (import == NULL) {
			rwd_say(why, why_size, "libugg.air.dylib has no rwa_texture_from_surface");
			return NULL;
		}
		texture = import(mesa_device, want, (int)id, (uint32_t)(surface.offset + pl.offset), pl.row_bytes, why,
		    why_size);
		if (texture != NULL && took != NULL) {
			*took = surface;
			took->width = pl.width;
			took->height = pl.height;
			took->rowBytes = pl.row_bytes;
		}
		return texture;
	}

	if (rwd_format_of_metal(want->pixel_format, &fourcc, &bytes_per_pixel, why, why_size) != 0) {
		return NULL;
	}
	if (want->width > surface.width || want->height > surface.height) {
		rwd_say(why, why_size, "surface %u is %ux%u and descriptor asks for %ux%u",
		    id, surface.width, surface.height, want->width, want->height);
		return NULL;
	}
	rwd_padded_note(id, surface.width, surface.height, want);
	if (surface.pixelFormat != fourcc) {
		rwd_say(why, why_size, "surface %u is '%c%c%c%c' and Metal format %u expects '%c%c%c%c'",
		    id, (char)(surface.pixelFormat >> 24), (char)(surface.pixelFormat >> 16),
		    (char)(surface.pixelFormat >> 8), (char)surface.pixelFormat, want->pixel_format,
		    (char)(fourcc >> 24), (char)(fourcc >> 16), (char)(fourcc >> 8), (char)fourcc);
		return NULL;
	}
	if (rwd_surface_fits_adreno(&surface, bytes_per_pixel, why, why_size) != 0) {
		return NULL;
	}
	import = rwd_import();
	if (import == NULL) {
		rwd_say(why, why_size, "libugg.air.dylib is not loaded or lacks rwa_texture_from_surface");
		return NULL;
	}
	texture = import(mesa_device, want, (int)id, surface.offset, surface.rowBytes, why, why_size);
	if (texture == NULL) {
		return NULL;
	}
	if (took != NULL) {
		*took = surface;
	}
	return texture;
}
