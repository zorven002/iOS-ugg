/*
 * ugg-adhoc-sign: host/device CLI wrapper around adhoc_sign.c (MIT, from hakios-alioth).
 *
 * Usage:
 *   ugg-adhoc-sign is-macho <file>
 *   ugg-adhoc-sign entitlements <file>
 *   ugg-adhoc-sign inspect <file>
 *   ugg-adhoc-sign sign <file> <identifier> [entitlements.plist]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "adhoc_sign.h"

static char *
read_all(const char *path, size_t *out_len)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return NULL;
	if (fseek(f, 0, SEEK_END) != 0) {
		fclose(f);
		return NULL;
	}
	long sz = ftell(f);
	if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
		fclose(f);
		return NULL;
	}
	char *buf = malloc((size_t)sz + 1);
	if (!buf) {
		fclose(f);
		return NULL;
	}
	size_t n = fread(buf, 1, (size_t)sz, f);
	fclose(f);
	if (n != (size_t)sz) {
		free(buf);
		return NULL;
	}
	buf[n] = '\0';
	*out_len = n;
	return buf;
}

int
main(int argc, char **argv)
{
	if (argc < 3) {
		fprintf(stderr, "usage: ugg-adhoc-sign is-macho|entitlements|inspect|sign <file> [id [ents.plist]]\n");
		return 2;
	}
	const char *cmd = argv[1];
	const char *path = argv[2];

	if (strcmp(cmd, "is-macho") == 0) {
		return adhoc_is_macho(path) ? 0 : 1;
	}
	if (strcmp(cmd, "entitlements") == 0) {
		size_t len = 0;
		char *xml = adhoc_entitlements(path, &len);
		if (!xml)
			return 1;
		fwrite(xml, 1, len, stdout);
		free(xml);
		return 0;
	}
	if (strcmp(cmd, "inspect") == 0) {
		struct adhoc_report r;
		if (adhoc_inspect(path, &r) != 0) {
			fprintf(stderr, "ugg-adhoc-sign: cannot inspect %s\n", path);
			return 1;
		}
		printf("archs=%s\n", r.archs);
		printf("runs=%d\n", r.runs);
		printf("encrypted=%d\n", r.encrypted);
		printf("signature=%d\n", r.signature);
		printf("minos=%s\n", r.minos);
		printf("nlibs=%d\n", r.nlibs);
		for (int i = 0; i < r.nlibs; i++)
			printf("lib=%s%s\n", r.libs[i], r.libs_weak[i] ? " (weak)" : "");
		return 0;
	}
	if (strcmp(cmd, "sign") == 0) {
		if (argc < 4) {
			fprintf(stderr, "usage: ugg-adhoc-sign sign <file> <identifier> [entitlements.plist]\n");
			return 2;
		}
		const char *ident = argv[3];
		char *ents = NULL;
		size_t ent_len = 0;
		if (argc >= 5 && argv[4][0] != '\0') {
			ents = read_all(argv[4], &ent_len);
			if (!ents) {
				fprintf(stderr, "ugg-adhoc-sign: cannot read entitlements %s\n", argv[4]);
				return 1;
			}
		}
		char err[256] = "";
		int rc = adhoc_sign(path, ident, ents, ent_len, err, sizeof(err));
		free(ents);
		if (rc != 0) {
			fprintf(stderr, "ugg-adhoc-sign: %s: %s\n", path, err[0] ? err : "sign failed");
			return 1;
		}
		return 0;
	}
	fprintf(stderr, "ugg-adhoc-sign: unknown command %s\n", cmd);
	return 2;
}
