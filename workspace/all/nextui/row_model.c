// row_model.c — Carousel/Backdrop geometry (dp) and curves. SDL-free.
#include "row_model.h"
#include <math.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define ROW_HIDE_D 4.0f // items at d >= 4 are hidden; they fade over 3..4
#define ROW_EPS 1e-4f

static float clampf(float v, float lo, float hi) {
	return v < lo ? lo : (v > hi ? hi : v);
}

// Fritsch–Carlson monotone cubic through the shade keys.
#define SHADE_N 6
static const float shade_x[SHADE_N] = {0, .12f, .32f, .55f, .82f, 1};
static const float shade_y[SHADE_N] = {.85f, .60f, .20f, .28f, .62f, .80f};

static void shade_tangents(float* m) {
	float delta[SHADE_N - 1];
	for (int k = 0; k < SHADE_N - 1; k++)
		delta[k] = (shade_y[k + 1] - shade_y[k]) / (shade_x[k + 1] - shade_x[k]);
	m[0] = delta[0];
	m[SHADE_N - 1] = delta[SHADE_N - 2];
	for (int k = 1; k < SHADE_N - 1; k++)
		m[k] = delta[k - 1] * delta[k] <= 0 ? 0 : (delta[k - 1] + delta[k]) / 2;
	for (int k = 0; k < SHADE_N - 1; k++) {
		if (delta[k] == 0) {
			m[k] = m[k + 1] = 0;
			continue;
		}
		float a = m[k] / delta[k], b = m[k + 1] / delta[k], s = a * a + b * b;
		if (s > 9) {
			float tau = 3 / sqrtf(s);
			m[k] = tau * a * delta[k];
			m[k + 1] = tau * b * delta[k];
		}
	}
}

float Row_shade(float y_frac) {
	float m[SHADE_N]; // recomputed per call (a few flops): no shared state across threads
	shade_tangents(m);
	float x = clampf(y_frac, 0, 1);
	int k = 0;
	while (k < SHADE_N - 2 && x > shade_x[k + 1])
		k++;
	float h = shade_x[k + 1] - shade_x[k], t = (x - shade_x[k]) / h, t2 = t * t, t3 = t2 * t;
	return (2 * t3 - 3 * t2 + 1) * shade_y[k] + (t3 - 2 * t2 + t) * h * m[k] + (-2 * t3 + 3 * t2) * shade_y[k + 1] +
		   (t3 - t2) * h * m[k + 1];
}

float Row_backdropGain(float y_frac) {
	return (1.0f - ROW_BACKDROP_DIM) * (1.0f - Row_shade(y_frac));
}

// One running-sum box pass along a line of `len` samples spaced `stride` apart; zero outside the edges.
static void box_line(const unsigned char* src, unsigned char* dst, int len, int stride, int r) {
	int win = 2 * r + 1, sum = 0;
	for (int i = 0; i <= r && i < len; i++)
		sum += src[i * stride];
	for (int i = 0; i < len; i++) {
		dst[i * stride] = (unsigned char)((sum + win / 2) / win);
		int add = i + r + 1, sub = i - r;
		if (add < len)
			sum += src[add * stride];
		if (sub >= 0)
			sum -= src[sub * stride];
	}
}

void Row_boxBlurAlpha(unsigned char* a, unsigned char* tmp, int w, int h, int r, int passes) {
	if (!a || !tmp || w <= 0 || h <= 0 || r <= 0)
		return;
	for (int p = 0; p < passes; p++) {
		for (int y = 0; y < h; y++) // horizontal: a → tmp
			box_line(a + y * w, tmp + y * w, w, 1, r);
		for (int x = 0; x < w; x++) // vertical: tmp → a
			box_line(tmp + x, a + x, h, w, r);
	}
}
