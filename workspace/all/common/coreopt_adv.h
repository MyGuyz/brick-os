// Brick OS: which of a core's option groups are "advanced" (DESIGN 6.7c, 7.1a): hacks, GPU-plugin settings and
// debugging fold under "Show advanced options", in the in-game Options and in Settings alike. By the group's
// English name, as the cores give it.
#ifndef COREOPT_ADV_H
#define COREOPT_ADV_H
#include <ctype.h>

static inline int coreoptAdvanced(const char* name) {
	static const char* words[] = {"advanced", "hack", "debug", "gpu plugin", 0};
	for (const char* p = name; p && *p; p++)
		for (int w = 0; words[w]; w++) {
			const char *a = p, *b = words[w];
			while (*b && tolower((unsigned char)*a) == *b)
				a++, b++;
			if (!*b)
				return 1;
		}
	return 0;
}
#endif
