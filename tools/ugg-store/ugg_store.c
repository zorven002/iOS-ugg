/*
 * libugg.store.dylib: App Store / AppleMediaServices unblock hook for ugg (iOS 16.7.16).
 *
 * Ported from xiongnemo/hakios-alioth's userland/src/inject_store.c (MIT, Copyright (c) 2026
 * Darwin on redwood / hakios-alioth contributors).
 *
 * Cuts the three deadlocks that leave stock AppStore.app / appstored spinning forever on
 * non-Apple hardware without FairPlay hardware keys or a SIM:
 *   1. Storefront getters (ACAccount / AMSBag*): answer with the storefront configured in
 *      /usr/local/etc/ugg-storefront (default "143441-1,29", US) when nil.
 *   2. -[AMSUserAgent _sharedComponentFairPlayDeviceType]: return immediately instead of
 *      blocking forever on com.apple.fairplayd.H2's MachService port.
 *   3. -[ACAccountStore _ams_localiTunesAccountAfterUpdatingStorefront:] and
 *      -[ACAccountStore _updateStorefrontInLocalAccount:]: return ams_localiTunesAccount
 *      immediately (breaks circular bag <-> local-account update deadlock).
 *   4. -[NSMutableURLRequest ams_addCookiesForAccount:clientInfo:bag:cleanupGlobalCookies:]:
 *      return NULL immediately (breaks amsaccountsd wait on signed-out devices).
 */
#include <CoreFoundation/CoreFoundation.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <objc/message.h>
#include <objc/runtime.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define UGG_DEFAULT_STOREFRONT    "143441-1,29"
#define UGG_STOREFRONT_CONFIG     "/usr/local/etc/ugg-storefront"
#define UGG_FAIRPLAY_DEVICE_TYPE  "UGG-INJECTED-NOT-A-FAIRPLAY-DEVICE"

static char storefront_buf[64] = UGG_DEFAULT_STOREFRONT;
static CFStringRef storefront_cf;
static CFStringRef fairplay_type_cf;
static const char *who = "store";
static bool verbose_console;
static int log_fd = -2;
static pthread_mutex_t hook_lock = PTHREAD_MUTEX_INITIALIZER;

static void
say(const char *fmt, ...)
{
	char line[512];
	va_list ap;
	int n;

	va_start(ap, fmt);
	n = vsnprintf(line, sizeof(line), fmt, ap);
	va_end(ap);
	if (n <= 0)
		return;
	if (n > (int)sizeof(line) - 1)
		n = (int)sizeof(line) - 1;

	if (log_fd == -2) {
		log_fd = open("/var/tmp/ugg-store.log", O_WRONLY | O_CREAT | O_APPEND, 0644);
		if (log_fd < 0 && verbose_console)
			log_fd = open("/dev/console", O_WRONLY | O_APPEND);
	}
	if (log_fd >= 0)
		(void)write(log_fd, line, (size_t)n);
	if (verbose_console) {
		static int cons = -2;
		if (cons == -2)
			cons = open("/dev/console", O_WRONLY | O_APPEND);
		if (cons >= 0)
			(void)write(cons, line, (size_t)n);
	}
}

static void
load_storefront_config(void)
{
	int fd = open(UGG_STOREFRONT_CONFIG, O_RDONLY);
	if (fd < 0)
		return;
	char tmp[64];
	ssize_t r = read(fd, tmp, sizeof(tmp) - 1);
	close(fd);
	if (r <= 0)
		return;
	tmp[r] = '\0';
	/* Take first non-comment, non-empty line */
	char *p = tmp;
	while (*p) {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
			p++;
		if (*p == '#') {
			while (*p && *p != '\n')
				p++;
			continue;
		}
		if (!*p)
			break;
		char *end = p;
		while (*end && *end != '\r' && *end != '\n' && *end != ' ' && *end != '\t')
			end++;
		size_t len = (size_t)(end - p);
		if (len >= 4 && len < sizeof(storefront_buf)) {
			memcpy(storefront_buf, p, len);
			storefront_buf[len] = '\0';
		}
		break;
	}
}

/* ---- 1. Storefront getters -------------------------------------------------------------------- */

static id (*old_ams_storefront)(id, SEL);
static id
new_ams_storefront(id self, SEL _cmd)
{
	id was = old_ams_storefront ? old_ams_storefront(self, _cmd) : NULL;
	return was ? was : (id)storefront_cf;
}

static id (*old_copy_storefront)(id, SEL, id);
static id
new_copy_storefront(id self, SEL _cmd, id account)
{
	id was = old_copy_storefront ? old_copy_storefront(self, _cmd, account) : NULL;
	return was ? was : (id)storefront_cf;
}

static id (*old_cached_storefront)(id, SEL);
static id
new_cached_storefront(id self, SEL _cmd)
{
	id was = old_cached_storefront ? old_cached_storefront(self, _cmd) : NULL;
	return was ? was : (id)storefront_cf;
}

static id (*old_bag_storefront_fixed)(id, SEL, id);
static id
new_bag_storefront_fixed(id self, SEL _cmd, id media_type)
{
	id was = old_bag_storefront_fixed ? old_bag_storefront_fixed(self, _cmd, media_type) : NULL;
	return was ? was : (id)storefront_cf;
}

static id (*old_bag_storefront_active)(id, SEL, id);
static id
new_bag_storefront_active(id self, SEL _cmd, id media_type)
{
	id was = old_bag_storefront_active ? old_bag_storefront_active(self, _cmd, media_type) : NULL;
	return was ? was : (id)storefront_cf;
}

/* ---- 2. FairPlay device type (avoid infinite Mach wait on fairplayd.H2) ----------------------- */

static id (*old_fp_device_type)(id, SEL);
static id
new_fp_device_type(id self, SEL _cmd)
{
	(void)self;
	(void)_cmd;
	return (id)fairplay_type_cf;
}

/* ---- 3. Circular local-account storefront update deadlocks ------------------------------------ */

static id (*old_after_updating)(id, SEL, void *);
static id
new_after_updating(id self, SEL _cmd, void *front)
{
	(void)_cmd;
	(void)front;
	return ((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("ams_localiTunesAccount"));
}

static void *(*old_update_storefront)(id, SEL, void *);
static void *
new_update_storefront(id self, SEL _cmd, void *account)
{
	(void)_cmd;
	(void)account;
	return (void *)((id (*)(id, SEL))objc_msgSend)(self, sel_registerName("ams_localiTunesAccount"));
}

/* ---- 4. Signed-out cookie wait on amsaccountsd ------------------------------------------------ */

static void *(*old_add_cookies4)(id, SEL, void *, void *, void *, void *);
static void *
new_add_cookies4(id self, SEL _cmd, void *account, void *client, void *bag, void *cleanup)
{
	(void)self;
	(void)_cmd;
	(void)account;
	(void)client;
	(void)bag;
	(void)cleanup;
	return NULL;
}

/* ---- Hook installation table ------------------------------------------------------------------ */

struct hook_entry {
	const char *class_name;
	const char *selector;
	bool class_method;
	IMP replacement;
	IMP *original;
	bool done;
};

static struct hook_entry hooks[] = {
	{ "ACAccount", "ams_storefront", false,
	  (IMP)new_ams_storefront, (IMP *)&old_ams_storefront, false },
	{ "ACAccount", "ams_copyStorefrontFromAccount:", false,
	  (IMP)new_copy_storefront, (IMP *)&old_copy_storefront, false },
	{ "AMSBagNetworkDataSource", "cachedStorefront", false,
	  (IMP)new_cached_storefront, (IMP *)&old_cached_storefront, false },
	{ "AMSBagFixedAccountProvider", "bagStorefrontForAccountMediaType:", false,
	  (IMP)new_bag_storefront_fixed, (IMP *)&old_bag_storefront_fixed, false },
	{ "AMSBagActiveAccountProvider", "bagStorefrontForAccountMediaType:", false,
	  (IMP)new_bag_storefront_active, (IMP *)&old_bag_storefront_active, false },
	{ "AMSUserAgent", "_sharedComponentFairPlayDeviceType", false,
	  (IMP)new_fp_device_type, (IMP *)&old_fp_device_type, false },
	{ "ACAccountStore", "_ams_localiTunesAccountAfterUpdatingStorefront:", false,
	  (IMP)new_after_updating, (IMP *)&old_after_updating, false },
	{ "ACAccountStore", "_updateStorefrontInLocalAccount:", false,
	  (IMP)new_update_storefront, (IMP *)&old_update_storefront, false },
	{ "NSMutableURLRequest", "ams_addCookiesForAccount:clientInfo:bag:cleanupGlobalCookies:", false,
	  (IMP)new_add_cookies4, (IMP *)&old_add_cookies4, false },
};

static void
apply_hooks(void)
{
	pthread_mutex_lock(&hook_lock);
	for (size_t i = 0; i < sizeof(hooks) / sizeof(hooks[0]); i++) {
		struct hook_entry *h = &hooks[i];
		if (h->done)
			continue;
		Class cls = objc_getClass(h->class_name);
		if (!cls)
			continue;
		SEL sel = sel_registerName(h->selector);
		Method m = h->class_method ? class_getClassMethod(cls, sel)
		                           : class_getInstanceMethod(cls, sel);
		if (!m)
			continue;
		/* Guard against mutating an inherited superclass method (e.g. NSObject). */
		Class super = class_getSuperclass(cls);
		if (super) {
			Method sm = h->class_method ? class_getClassMethod(super, sel)
			                            : class_getInstanceMethod(super, sel);
			if (sm == m) {
				h->done = true;
				continue;
			}
		}
		h->done = true;
		IMP orig = method_getImplementation(m);
		if (h->original && !*h->original)
			*h->original = orig;
		method_setImplementation(m, h->replacement);
		say("ugg-store(%s): hooked %c[%s %s]\n", who, h->class_method ? '+' : '-',
		    h->class_name, h->selector);
	}
	pthread_mutex_unlock(&hook_lock);
}

static void
image_added(const struct mach_header *header, intptr_t slide)
{
	(void)header;
	(void)slide;
	apply_hooks();
}

static void *
late_retry_thread(void *arg)
{
	(void)arg;
	for (int i = 0; i < 6; i++) {
		sleep(2);
		apply_hooks();
	}
	return NULL;
}

__attribute__((constructor))
static void
ugg_store_init(void)
{
	const char *name = getprogname();
	if (!name)
		return;
	if (strcmp(name, "appstored") != 0 &&
	    strcmp(name, "AppStore") != 0 &&
	    strcmp(name, "itunesstored") != 0)
		return;

	who = name;
	const char *vlog = getenv("UGG_STORE_LOG");
	verbose_console = (vlog && vlog[0] && vlog[0] != '0');
	load_storefront_config();
	storefront_cf = CFStringCreateWithCString(NULL, storefront_buf, kCFStringEncodingUTF8);
	fairplay_type_cf = CFStringCreateWithCString(NULL, UGG_FAIRPLAY_DEVICE_TYPE, kCFStringEncodingUTF8);
	say("ugg-store(%s): initialized (storefront=%s)\n", who, storefront_buf);

	_dyld_register_func_for_add_image(image_added);
	pthread_t tid;
	if (pthread_create(&tid, NULL, late_retry_thread, NULL) == 0)
		pthread_detach(tid);
}
