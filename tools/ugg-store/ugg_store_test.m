/*
 * ugg_store_test: inspect iTunes Store / AppleMediaServices local account and storefront.
 * Ported from xiongnemo/hakios-alioth's userland/src/store_test.m (MIT).
 *
 * Usage:
 *   ugg_store_test [user 501] show
 *   ugg_store_test [user 501] set 143441-1,29
 */
#import <Accounts/Accounts.h>
#import <Foundation/Foundation.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

@interface ACAccount (AppleMediaServices)
- (NSString *)ams_storefront;
- (void)ams_setStorefront:(NSString *)storefront;
- (BOOL)ams_isLocalAccount;
@end

@interface ACAccountStore (AppleMediaServices)
+ (instancetype)ams_sharedAccountStore;
- (ACAccount *)ams_localiTunesAccount;
- (ACAccount *)ams_localiTunesAccountAfterUpdatingStorefront:(NSString *)storefront;
- (void)ams_saveAccount:(ACAccount *)account;
@end

static NSString *const kiTunesStore = @"com.apple.account.iTunesStore";

static void
describe(const char *what, ACAccount *account)
{
	if (account == nil) {
		printf("ugg_store_test: %s: (none)\n", what);
		return;
	}
	printf("ugg_store_test: %s: user=%s id=%s storefront=%s\n",
	       what,
	       account.username.UTF8String ?: "(null)",
	       account.identifier.UTF8String ?: "(null)",
	       [account respondsToSelector:@selector(ams_storefront)]
	           ? (account.ams_storefront.UTF8String ?: "(null)")
	           : "?");
}

static void
show(ACAccountStore *store, const char *when)
{
	ACAccountType *type = [store accountTypeWithAccountTypeIdentifier:kiTunesStore];
	NSArray<ACAccount *> *accounts = type != nil ? [store accountsWithAccountType:type] : nil;
	printf("ugg_store_test: %s: accountsd has %lu iTunesStore account(s)\n",
	       when, (unsigned long)accounts.count);
	for (ACAccount *a in accounts)
		describe(when, a);
	if ([store respondsToSelector:@selector(ams_localiTunesAccount)])
		describe("ams_localiTunesAccount", store.ams_localiTunesAccount);
}

int
main(int argc, char **argv)
{
	@autoreleasepool {
		int argi = 1;
		if (argc > 2 && strcmp(argv[1], "user") == 0) {
			uid_t u = (uid_t)atoi(argv[2]);
			setgid(u);
			setuid(u);
			argi = 3;
		}
		dlopen("/System/Library/PrivateFrameworks/AppleMediaServices.framework/AppleMediaServices", RTLD_NOW);
		ACAccountStore *store = [ACAccountStore respondsToSelector:@selector(ams_sharedAccountStore)]
		                            ? [ACAccountStore ams_sharedAccountStore]
		                            : [[ACAccountStore alloc] init];
		const char *action = argi < argc ? argv[argi] : "show";
		show(store, "before");
		if (strcmp(action, "set") == 0 && argi + 1 < argc) {
			NSString *sf = [NSString stringWithUTF8String:argv[argi + 1]];
			ACAccount *local = [store respondsToSelector:@selector(ams_localiTunesAccount)]
			                       ? store.ams_localiTunesAccount
			                       : nil;
			if (local && [local respondsToSelector:@selector(ams_setStorefront:)]) {
				[local ams_setStorefront:sf];
				if ([store respondsToSelector:@selector(ams_saveAccount:)])
					[store ams_saveAccount:local];
				printf("ugg_store_test: set storefront to %s\n", sf.UTF8String);
			}
			show(store, "after");
		}
	}
	return 0;
}
