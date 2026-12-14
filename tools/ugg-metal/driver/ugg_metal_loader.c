/*
 * ugg Metal: app-side Metal device registration dylib (libugg.metal-loader.dylib).
 *
 * Adapted from xiongnemo/hakios-alioth's inject_ui.c (metal_for_allowed(), MIT).
 *
 * When injected into third-party apps (via DYLD_INSERT_LIBRARIES once kernel multi-client GPU
 * policy 0256 is active), this constructor checks the allow-list:
 *   - boot-arg `metal_apps=ID,ID,...` or `metal_apps=*` (default: `*`; `metal_apps=` disables)
 *   - `/usr/local/etc/ugg-metal-apps` (one bundle ID per line, `-ID` excludes from `*`)
 *   - boot-arg `metal_flutter=1` (auto-allows apps embedding Flutter.framework)
 *
 * For allowed third-party apps (never backboardd, SpringBoard, or .appex extensions), it calls
 * MTLCreateSystemDefaultDevice() once to initialize Metal's internal _deviceArray, loads
 * /usr/local/lib/ugg-metal/libugg.metal.dylib, instantiates UggMetalDevice against the
 * IOAcceleratorES IOKit service, and registers it with MTLAddDevice().
 */

#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <unistd.h>

#include "ugg_statusbar_fix.h"

#define UGG_METAL_DRIVER    "/usr/local/lib/ugg-metal/libugg.metal.dylib"
#define UGG_METAL_APPS_FILE "/usr/local/etc/ugg-metal-apps"

static void
ugg_say(const char *fmt, ...)
{
	static int console = -1;
	char line[512];
	va_list ap;
	int n = snprintf(line, sizeof(line), "ugg-metal-loader[%s %d]: ",
			 getprogname() ? getprogname() : "?", (int)getpid());

	va_start(ap, fmt);
	n += vsnprintf(line + n, sizeof(line) - (size_t)n, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof(line) - 1)
		n = (int)sizeof(line) - 1;
	if (console < 0)
		console = open("/dev/console", O_WRONLY);
	(void)write(console >= 0 ? console : 2, line, (size_t)n);
}

static bool
is_third_party_app(const char *path)
{
	if (!path || !*path)
		return false;
	if (strstr(path, ".appex/") != NULL)
		return false;
	if (strncmp(path, "/private/var/containers/Bundle/Application/", 43) == 0 ||
	    strncmp(path, "/var/containers/Bundle/Application/", 35) == 0)
		return true;
	return false;
}

static bool
metal_listed(const char *want, const char *list, char separator)
{
	size_t n = strlen(want);

	for (const char *p = list; p != NULL && *p != '\0';) {
		const char *end = strchr(p, separator);
		size_t len = end != NULL ? (size_t)(end - p) : strlen(p);

		while (len != 0 && (*p == ' ' || *p == '\t')) {
			p++;
			len--;
		}
		while (len != 0 && (p[len - 1] == ' ' || p[len - 1] == '\t' ||
				    p[len - 1] == '\r' || p[len - 1] == '\n')) {
			len--;
		}
		if (len == n && strncmp(p, want, n) == 0)
			return true;
		if (end == NULL)
			break;
		p = end + 1;
	}
	return false;
}

__attribute__((constructor))
static void
ugg_metal_loader_init(void)
{
	ugg_fix_statusbar();
	char path[1024] = "", args[1024] = "", apps[1024] = "", file[4096] = "", bundle_id[256] = "";
	uint32_t path_size = sizeof(path);
	size_t args_size = sizeof(args) - 1;
	const char *a;
	int fd;

	if (_NSGetExecutablePath(path, &path_size) != 0)
		return;
	if (!is_third_party_app(path))
		return;

	(void)sysctlbyname("kern.bootargs", args, &args_size, NULL, 0);
	if ((a = strstr(args, "metal_apps=")) != NULL) {
		size_t k = 0;
		for (a += 11; *a != '\0' && *a != ' ' && k < sizeof(apps) - 1; a++)
			apps[k++] = *a;
		apps[k] = '\0';
	} else {
		strcpy(apps, "*");
	}

	if ((fd = open(UGG_METAL_APPS_FILE, O_RDONLY)) >= 0) {
		ssize_t got = read(fd, file, sizeof(file) - 1);
		file[got > 0 ? got : 0] = '\0';
		close(fd);
	}

	bool flutter = false;
	if (strstr(args, "metal_flutter=1") != NULL) {
		char framework[sizeof(path) + 48];
		const char *slash = strrchr(path, '/');
		if (slash != NULL) {
			snprintf(framework, sizeof(framework), "%.*s/Frameworks/Flutter.framework/Flutter",
				 (int)(slash - path), path);
			flutter = access(framework, F_OK) == 0;
		}
	}
	if (apps[0] == '\0' && file[0] == '\0' && !flutter)
		return;

	void *cf = dlopen("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation", RTLD_NOW);
	void *(*main_bundle)(void) = cf ? (void *(*)(void))dlsym(cf, "CFBundleGetMainBundle") : NULL;
	const void *(*identifier)(void *) = cf ? (const void *(*)(void *))dlsym(cf, "CFBundleGetIdentifier") : NULL;
	bool (*c_string)(const void *, char *, long, uint32_t) =
	    cf ? (bool (*)(const void *, char *, long, uint32_t))dlsym(cf, "CFStringGetCString") : NULL;
	void *bundle = main_bundle ? main_bundle() : NULL;
	const void *bid = bundle && identifier ? identifier(bundle) : NULL;

	if (bid == NULL || c_string == NULL ||
	    !c_string(bid, bundle_id, sizeof(bundle_id), 0x08000100 /* kCFStringEncodingUTF8 */)) {
		ugg_say("no bundle ID; skipping Metal registration\n");
		return;
	}

	bool everyone = metal_listed("*", apps, ',') || metal_listed("*", file, '\n');
	char refused[260];
	snprintf(refused, sizeof(refused), "-%s", bundle_id);
	if (everyone && (metal_listed(refused, apps, ',') || metal_listed(refused, file, '\n'))) {
		ugg_say("%s excluded via -%s\n", bundle_id, bundle_id);
		return;
	}
	if (!everyone && !metal_listed(bundle_id, apps, ',') && !metal_listed(bundle_id, file, '\n') && !flutter)
		return;

	void *metal = dlopen("/System/Library/Frameworks/Metal.framework/Metal", RTLD_NOW);
	void (*add)(id) = metal ? (void (*)(id))dlsym(metal, "MTLAddDevice") : NULL;
	id (*system_default)(void) = metal ? (id (*)(void))dlsym(metal, "MTLCreateSystemDefaultDevice") : NULL;
	void *iokit = dlopen("/System/Library/Frameworks/IOKit.framework/IOKit", RTLD_NOW);
	void *(*matching)(const char *) = iokit ? (void *(*)(const char *))dlsym(iokit, "IOServiceMatching") : NULL;
	unsigned (*service_of)(unsigned, void *) = iokit ? (unsigned (*)(unsigned, void *))dlsym(iokit,
	    "IOServiceGetMatchingService") : NULL;

	if (add == NULL || system_default == NULL || matching == NULL || service_of == NULL) {
		ugg_say("%s: missing Metal or IOKit symbols\n", bundle_id);
		return;
	}

	/* Initialize Metal's internal _deviceArray before MTLAddDevice; don't double-register. */
	id found = system_default();
	if (found != nil) {
		((void (*)(id, SEL))objc_msgSend)(found, sel_registerName("release"));
		return;
	}

	if (dlopen(UGG_METAL_DRIVER, RTLD_NOW) == NULL) {
		ugg_say("%s: dlopen(%s) failed: %s\n", bundle_id, UGG_METAL_DRIVER, dlerror() ?: "unknown");
		return;
	}
	Class device_class = objc_getClass("UggMetalDevice");
	if (device_class == Nil)
		device_class = objc_getClass("AliothMetalDevice");
	if (device_class == Nil) {
		ugg_say("%s: UggMetalDevice class not found\n", bundle_id);
		return;
	}

	unsigned service = service_of(0, matching("IOAcceleratorES"));
	if (service == 0) {
		ugg_say("%s: no IOAcceleratorES service\n", bundle_id);
		return;
	}

	id device = ((id (*)(id, SEL, unsigned))objc_msgSend)(
	    ((id (*)(id, SEL))objc_msgSend)((id)device_class, sel_registerName("alloc")),
	    sel_registerName("initWithAcceleratorPort:"), service);
	if (device == nil) {
		ugg_say("%s: -initWithAcceleratorPort: returned nil\n", bundle_id);
		return;
	}

	add(device);
	ugg_say("%s: registered UggMetalDevice (Adreno 505)\n", bundle_id);
}
