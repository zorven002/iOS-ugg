/*
 * ugg_statusbar_fix.h — Replace UIKit's red rdar://45025538 fallback status bar
 * (_UIStatusBarVisualProvider_Fallback) with _UIStatusBarVisualProvider_LegacyPhone
 * so native 720x1280 (360x640 @2x) renders the clean single-row iPhone status bar
 * without changing display resolution.
 *
 * Uses per-slot static trampolines (never looks up `orig` by `self`) so `[super ...]`
 * forwarding between _UIStatusBarVisualProvider subclasses can never recurse.
 * Must only be called from a constructor (never inside objc_addLoadImageFunc while
 * libobjc holds runtimeLock).
 */
#ifndef UGG_STATUSBAR_FIX_H
#define UGG_STATUSBAR_FIX_H

#include <objc/message.h>
#include <objc/runtime.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool ugg_sb_installed;
static Class ugg_sb_fallback_cls;
static Class ugg_sb_legacy_cls;
static IMP ugg_sb_orig_set_vpc;

#define UGG_SB_SLOTS 8
static IMP ugg_sb_orig2[UGG_SB_SLOTS];
static IMP ugg_sb_orig1[UGG_SB_SLOTS];
static unsigned ugg_sb_n2, ugg_sb_n1;

static bool ugg_sb_is_fallback(Class c)
{
	if (!c) return true;
	if (c == ugg_sb_fallback_cls) return true;
	const char *name = class_getName(c);
	return name && strcmp(name, "_UIStatusBarVisualProvider_Fallback") == 0;
}

#define UGG_SB_DEF_TRAMP2(idx) \
static Class ugg_sb_tramp2_##idx(id self, SEL cmd, id a, id b) { \
	IMP orig = ugg_sb_orig2[idx]; \
	Class ret = orig ? ((Class (*)(id, SEL, id, id))orig)(self, cmd, a, b) : Nil; \
	if (ugg_sb_is_fallback(ret) && ugg_sb_legacy_cls) return ugg_sb_legacy_cls; \
	return ret; \
}

#define UGG_SB_DEF_TRAMP1(idx) \
static Class ugg_sb_tramp1_##idx(id self, SEL cmd, id a) { \
	IMP orig = ugg_sb_orig1[idx]; \
	Class ret = orig ? ((Class (*)(id, SEL, id))orig)(self, cmd, a) : Nil; \
	if (ugg_sb_is_fallback(ret) && ugg_sb_legacy_cls) return ugg_sb_legacy_cls; \
	return ret; \
}

UGG_SB_DEF_TRAMP2(0) UGG_SB_DEF_TRAMP2(1) UGG_SB_DEF_TRAMP2(2) UGG_SB_DEF_TRAMP2(3)
UGG_SB_DEF_TRAMP2(4) UGG_SB_DEF_TRAMP2(5) UGG_SB_DEF_TRAMP2(6) UGG_SB_DEF_TRAMP2(7)

UGG_SB_DEF_TRAMP1(0) UGG_SB_DEF_TRAMP1(1) UGG_SB_DEF_TRAMP1(2) UGG_SB_DEF_TRAMP1(3)
UGG_SB_DEF_TRAMP1(4) UGG_SB_DEF_TRAMP1(5) UGG_SB_DEF_TRAMP1(6) UGG_SB_DEF_TRAMP1(7)

static const IMP ugg_sb_tramps2[UGG_SB_SLOTS] = {
	(IMP)ugg_sb_tramp2_0, (IMP)ugg_sb_tramp2_1, (IMP)ugg_sb_tramp2_2, (IMP)ugg_sb_tramp2_3,
	(IMP)ugg_sb_tramp2_4, (IMP)ugg_sb_tramp2_5, (IMP)ugg_sb_tramp2_6, (IMP)ugg_sb_tramp2_7,
};
static const IMP ugg_sb_tramps1[UGG_SB_SLOTS] = {
	(IMP)ugg_sb_tramp1_0, (IMP)ugg_sb_tramp1_1, (IMP)ugg_sb_tramp1_2, (IMP)ugg_sb_tramp1_3,
	(IMP)ugg_sb_tramp1_4, (IMP)ugg_sb_tramp1_5, (IMP)ugg_sb_tramp1_6, (IMP)ugg_sb_tramp1_7,
};

static void ugg_sb_hook_set_vpc(id self, SEL cmd, Class vpc)
{
	if (ugg_sb_is_fallback(vpc) && ugg_sb_legacy_cls) {
		vpc = ugg_sb_legacy_cls;
	}
	if (ugg_sb_orig_set_vpc) {
		((void (*)(id, SEL, Class))ugg_sb_orig_set_vpc)(self, cmd, vpc);
	}
}

static id ugg_sb_fallback_alloc_with_zone(id self, SEL cmd, void *zone)
{
	(void)self;
	if (ugg_sb_legacy_cls) {
		return ((id (*)(id, SEL, void *))objc_msgSend)((id)ugg_sb_legacy_cls, cmd, zone);
	}
	return nil;
}

static void ugg_sb_hook_own_class_method(Class cls, const char *sel_name, bool two_args)
{
	if (!cls) return;
	if (two_args ? (ugg_sb_n2 >= UGG_SB_SLOTS) : (ugg_sb_n1 >= UGG_SB_SLOTS)) return;
	Class meta = object_getClass((id)cls);
	if (!meta) return;
	SEL sel = sel_registerName(sel_name);
	unsigned int count = 0;
	Method *list = class_copyMethodList(meta, &count);
	if (!list) return;
	for (unsigned int i = 0; i < count; i++) {
		if (method_getName(list[i]) == sel) {
			if (two_args) {
				unsigned slot = ugg_sb_n2++;
				ugg_sb_orig2[slot] = method_setImplementation(list[i], ugg_sb_tramps2[slot]);
			} else {
				unsigned slot = ugg_sb_n1++;
				ugg_sb_orig1[slot] = method_setImplementation(list[i], ugg_sb_tramps1[slot]);
			}
			break;
		}
	}
	free(list);
}

static void ugg_fix_statusbar(void)
{
	if (ugg_sb_installed) return;
	/* Never touch headless daemons (e.g. iconservicesagent, backboardd). */
	const char *prog = getprogname();
	if (prog && (strcmp(prog, "iconservicesagent") == 0 || strcmp(prog, "backboardd") == 0)) {
		return;
	}
	Class fallback = objc_getClass("_UIStatusBarVisualProvider_Fallback");
	Class legacy = objc_getClass("_UIStatusBarVisualProvider_LegacyPhone");
	if (!fallback || !legacy) return;

	ugg_sb_installed = true;
	ugg_sb_fallback_cls = fallback;
	ugg_sb_legacy_cls = legacy;

	static const char *const cls_names[] = {
		"_UIStatusBarVisualProvider_iOS",
		"_UIStatusBarVisualProvider_Phone",
		"_UIStatusBarVisualProvider_Split",
		"_UIStatusBar",
		"UIStatusBar_Modern",
	};
	static const char *const sels_2[] = {
		"visualProviderSubclassForScreen:visualProviderInfo:",
		"visualProviderClassForScreen:visualProviderInfo:",
		"_visualProviderClassForScreen:visualProviderInfo:",
	};
	static const char *const sels_1[] = {
		"visualProviderSubclassForScreen:",
		"visualProviderClassForScreen:",
		"_visualProviderClassForScreen:",
	};

	for (size_t c = 0; c < sizeof(cls_names) / sizeof(cls_names[0]); c++) {
		Class cls = objc_getClass(cls_names[c]);
		if (!cls) continue;
		for (size_t s = 0; s < sizeof(sels_2) / sizeof(sels_2[0]); s++) {
			ugg_sb_hook_own_class_method(cls, sels_2[s], true);
		}
		for (size_t s = 0; s < sizeof(sels_1) / sizeof(sels_1[0]); s++) {
			ugg_sb_hook_own_class_method(cls, sels_1[s], false);
		}
	}

	Class sb = objc_getClass("_UIStatusBar");
	if (sb) {
		Method m = class_getInstanceMethod(sb, sel_registerName("setVisualProviderClass:"));
		if (m) {
			ugg_sb_orig_set_vpc = method_setImplementation(m, (IMP)ugg_sb_hook_set_vpc);
		}
	}

	Class fb_meta = object_getClass((id)fallback);
	if (fb_meta) {
		(void)class_addMethod(fb_meta, sel_registerName("allocWithZone:"),
		    (IMP)ugg_sb_fallback_alloc_with_zone, "@@:^{_NSZone=}");
	}

	fprintf(stderr, "UGG STATUSBAR: rdar://45025538 fallback -> _UIStatusBarVisualProvider_LegacyPhone (hooks=%u)\n",
	    ugg_sb_n2 + ugg_sb_n1);
	(void)fflush(stderr);
}

#endif /* UGG_STATUSBAR_FIX_H */
