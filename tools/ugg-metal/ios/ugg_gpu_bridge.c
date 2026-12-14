/*
 * ugg Metal: the GPU calls the Metal driver (driver/ugg_metal.m) makes OUTSIDE Mesa, on the same
 * santoni-graphics client Mesa uses in this process.
 *
 * Why it is here and not in the driver: on the K40 the driver opens the kernel's HakiosGPU service a
 * second time (IOServiceOpen type 0) for chip id, GMEM size and a fallback buffer path. On ugg the
 * santoni transport (tools/santoni-graphics/drm.c) owns ONE client per process -- a second IOKit
 * open would be a second owner lease, which SantoniGraphics refuses. So every such call goes through
 * the libdrm facade Mesa itself goes through, on a dup of the token rwa_device_open got.
 *
 * Exported (default visibility) from libugg.air.dylib; ugg_metal.m resolves them with dlsym, so the
 * driver still loads (and answers "no GPU") when the library or the GPU is missing.
 *
 * MIT, as the rest of tools/ugg-metal (air/LICENSE).
 */
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <pthread.h>

#include "xf86drm.h"
#include "msm_drm.h"
#include "santoni_drm.h"

#define UGG_EXPORT __attribute__((visibility("default")))

/* Counters referenced by air_metal.c when alioth's fd-state-stream.patch is not applied. */
uint64_t hakios_fd_stat[32];

static pthread_mutex_t bridge_lock = PTHREAD_MUTEX_INITIALIZER;
static int bridge_fd = -1;

/* 0 or the token; opened once, kept for the process (closing the last token ends the lease) */
UGG_EXPORT int
ugg_gpu_open(void)
{
	pthread_mutex_lock(&bridge_lock);
	if (bridge_fd < 0) {
		int fd = drmOpenWithType("msm", NULL, DRM_NODE_RENDER);
		if (fd >= 0)
			bridge_fd = fd;
	}
	int r = bridge_fd;
	pthread_mutex_unlock(&bridge_lock);
	return r < 0 ? 0 : r;
}

UGG_EXPORT bool
ugg_gpu_param(uint32_t which, uint64_t *value)
{
	struct drm_msm_param p = { .pipe = MSM_PIPE_3D0, .param = which };
	int fd = ugg_gpu_open();

	if (!fd || !value || drmCommandWriteRead(fd, DRM_MSM_GET_PARAM, &p, sizeof(p)) != 0)
		return false;
	*value = p.value;
	return true;
}

/* a write-combined buffer: its handle, the address the GPU sees and the one this process sees */
UGG_EXPORT bool
ugg_gpu_bo_new(uint64_t size, uint32_t *handle, uint64_t *iova, void **cpu)
{
	int fd = ugg_gpu_open();
	struct drm_msm_gem_new n = { .size = size, .flags = MSM_BO_WC };

	if (!fd || !handle || drmCommandWriteRead(fd, DRM_MSM_GEM_NEW, &n, sizeof(n)) != 0 || !n.handle)
		return false;
	*handle = n.handle;
	if (iova) {
		struct drm_msm_gem_info i = { .handle = n.handle, .info = MSM_INFO_GET_IOVA };
		*iova = drmCommandWriteRead(fd, DRM_MSM_GEM_INFO, &i, sizeof(i)) == 0 ? i.value : 0;
	}
	if (cpu) {
		struct drm_msm_gem_info o = { .handle = n.handle, .info = MSM_INFO_GET_OFFSET };
		*cpu = drmCommandWriteRead(fd, DRM_MSM_GEM_INFO, &o, sizeof(o)) == 0 ?
		       sgfx_drm_bo_map(fd, o.value, (size_t)size) : NULL;
	}
	return true;
}

UGG_EXPORT void
ugg_gpu_bo_close(uint32_t handle)
{
	int fd = ugg_gpu_open();
	struct drm_gem_close c = { .handle = handle };

	if (fd && handle)
		(void)drmIoctl(fd, DRM_IOCTL_GEM_CLOSE, &c);
}

/* the zero-copy display path of 0255: the GPU's last write to an IOSurface, for MDP5 RGB0 scanout */
UGG_EXPORT bool
ugg_gpu_surface_fence(uint32_t surface_id)
{
	int fd = ugg_gpu_open();
	uint32_t submitted = 0, completed = 0;

	if (!fd || !sgfx_drm_status(fd, &submitted, &completed))
		return false;
	return sgfx_drm_set_surface_fence(fd, surface_id, submitted);
}

/* one word for the device's name: "Adreno 505 (chip 0x5000500, ugg)" */
UGG_EXPORT uint64_t
ugg_gpu_chip_id(void)
{
	uint64_t v = 0;
	return ugg_gpu_param(MSM_PARAM_CHIP_ID, &v) ? v : 0;
}
