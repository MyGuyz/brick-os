// Brick OS: Thai for the emulator (core) options, from res/lang/th-coreopts.txt (DESIGN 6.7c):
// "<key>" the option's name, "<key>.desc" its description, "<key>=<value>" a value's name.
// Used by Settings' per-console page and by the in-game Options (the same table for both).
// Header-only (static): include it in one file per app. Needs defines.h (RES_PATH) and i18n.h.
#ifndef COREOPT_TH_H
#define COREOPT_TH_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
	char* k;
	char* v;
} CoreOptTh;
static CoreOptTh* coreopt_th;
static int coreopt_th_n;
static int coreopt_th_loaded;

static int coreoptTh_cmp(const void* a, const void* b) {
	return strcmp(((const CoreOptTh*)a)->k, ((const CoreOptTh*)b)->k);
}

static void coreoptTh_load(void) {
	if (coreopt_th_loaded)
		return;
	coreopt_th_loaded = 1;
	if (!strcmp(I18N_text("Settings"), "Settings")) // not Thai: the cores' own English
		return;
	FILE* f = fopen(RES_PATH "/lang/th-coreopts.txt", "r");
	if (!f)
		return;
	int cap = 1024;
	coreopt_th = malloc(sizeof(CoreOptTh) * cap);
	char line[2048];
	while (fgets(line, sizeof(line), f)) {
		line[strcspn(line, "\r\n")] = 0;
		char* t = strchr(line, '\t');
		if (!t || line[0] == '#')
			continue;
		*t++ = 0;
		if (coreopt_th_n == cap)
			coreopt_th = realloc(coreopt_th, sizeof(CoreOptTh) * (cap *= 2));
		coreopt_th[coreopt_th_n].k = strdup(line), coreopt_th[coreopt_th_n].v = strdup(t), coreopt_th_n++;
	}
	fclose(f);
	qsort(coreopt_th, coreopt_th_n, sizeof(CoreOptTh), coreoptTh_cmp);
}

// the Thai for "<key>", "<key>.desc" or "<key>=<value>", or NULL (then the core's English shows)
static const char* coreoptTh_get(const char* key) {
	coreoptTh_load();
	if (!coreopt_th_n)
		return NULL;
	CoreOptTh q = {(char*)key, NULL};
	CoreOptTh* r = bsearch(&q, coreopt_th, coreopt_th_n, sizeof(CoreOptTh), coreoptTh_cmp);
	return r ? r->v : NULL;
}

#endif
