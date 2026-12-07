// Background decode of bundled menu art (artloader.h). MenuArt_load touches no shared state (IMG_Load, a format
// conversion and AreaScale on its own surfaces), so it runs on the worker as is; the caches it feeds (MenuArt's,
// the controller art's) stay main-thread only and only ever take finished surfaces from here.

#include "artloader.h"
#include "menuart.h"

#include "defines.h"

#include <string.h>

#define ART_JOBS 96 // MenuArt's slots (menuart.c): a warm-up of every logo in a tab still fits

typedef enum { JOB_FREE = 0,
			   JOB_QUEUED,
			   JOB_WORKING,
			   JOB_READY } JobState;

typedef struct {
	char file[MAX_PATH];
	int box_w, box_h, prio;
	JobState state;
	bool dropped; // cleared while decoding: free the result instead of handing it over
	bool failed;
	unsigned ready_seq; // when it became ready: a full queue replaces the oldest never-taken result first
	SDL_Surface* surface;
} ArtJob;

static ArtJob jobs[ART_JOBS];
static SDL_mutex* lock;
static SDL_cond* wake;
static SDL_Thread* worker;
static bool quitting;

void ArtLoader_clear(void) {
	if (!lock)
		return;
	SDL_LockMutex(lock);
	for (int i = 0; i < ART_JOBS; i++) {
		ArtJob* j = &jobs[i];
		if (j->state == JOB_WORKING) {
			j->dropped = true;
			continue;
		}
		if (j->surface)
			SDL_FreeSurface(j->surface);
		memset(j, 0, sizeof(*j));
	}
	SDL_UnlockMutex(lock);
}

void ArtLoader_quit(void) {
	if (!worker)
		return;
	SDL_LockMutex(lock);
	quitting = true;
	SDL_CondSignal(wake);
	SDL_UnlockMutex(lock);
	SDL_WaitThread(worker, NULL);
	worker = NULL;
	ArtLoader_clear();
}
