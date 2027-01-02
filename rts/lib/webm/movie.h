// SPDX-License-Identifier: MIT
#pragma once
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct Movie Movie;
// Input must stay alive until movie_close. Use one thread per handle.
Movie *movie_open(const uint8_t *bytes, size_t size, int *width, int *height,
                  double *duration);
// Decode once before video. Returns interleaved stereo sample count, zero for
// silent movies, -1 on failure. Caller releases samples with movie_free_audio.
int movie_audio(Movie *, int16_t **samples);
void movie_free_audio(int16_t *samples);
// Supply width * height * 4 bytes. Returns 1 for a frame, 0 at EOF, -1 on
// error.
int movie_next(Movie *, uint8_t *rgba, double *seconds);
void movie_close(Movie *);
#ifdef __cplusplus
}
#endif
