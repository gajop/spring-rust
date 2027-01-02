// SPDX-License-Identifier: MIT
#include "movie.h"
#include <dav1d/dav1d.h>
#include <errno.h>
#include <nestegg/nestegg.h>
#include <opus.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  const uint8_t *data;
  int64_t size, pos;
} Reader;
struct Movie {
  Reader reader;
  nestegg *demux;
  Dav1dContext *decoder;
  Dav1dData pending;
  int draining;
  unsigned video, audio;
  nestegg_video_params info;
  uint64_t duration;
};

static int64_t read_bytes(void *dst, size_t n, void *ctx) {
  Reader *r = ctx;
  if (n > (size_t)(r->size - r->pos))
    n = r->size - r->pos;
  memcpy(dst, r->data + r->pos, n);
  r->pos += n;
  return n;
}
static int seek_bytes(int64_t off, int whence, void *ctx) {
  Reader *r = ctx;
  int64_t base = whence == NESTEGG_SEEK_SET   ? 0
                 : whence == NESTEGG_SEEK_CUR ? r->pos
                                              : r->size;
  if (off < -base || off > r->size - base)
    return -1;
  r->pos = base + off;
  return 0;
}
static int64_t tell_bytes(void *ctx) { return ((Reader *)ctx)->pos; }
static int init(nestegg **demux, Reader *r) {
  r->pos = 0;
  nestegg_io io = {read_bytes, seek_bytes, tell_bytes, r};
  return nestegg_init(demux, io, NULL, r->size);
}

void movie_close(Movie *m) {
  if (!m)
    return;
  dav1d_data_unref(&m->pending);
  if (m->decoder)
    dav1d_close(&m->decoder);
  if (m->demux)
    nestegg_destroy(m->demux);
  free(m);
}
Movie *movie_open(const uint8_t *bytes, size_t size, int *width, int *height,
                  double *duration) {
  if (!bytes || !size || size > 512u * 1024 * 1024)
    return NULL;
  Movie *m = calloc(1, sizeof(*m));
  if (!m)
    return NULL;
  m->reader = (Reader){bytes, size, 0};
  unsigned count;
  if (init(&m->demux, &m->reader) < 0 ||
      nestegg_duration(m->demux, &m->duration) < 0 || !m->duration ||
      m->duration > 900000000000ULL ||
      nestegg_track_count(m->demux, &count) < 0)
    goto fail;
  m->video = m->audio = count;
  for (unsigned i = 0; i < count; i++) {
    int codec = nestegg_track_codec_id(m->demux, i);
    if (codec == NESTEGG_CODEC_AV1 && m->video == count)
      m->video = i;
    else if (codec == NESTEGG_CODEC_OPUS && m->audio == count)
      m->audio = i;
    else
      goto fail;
  }
  if (m->video == count ||
      nestegg_track_video_params(m->demux, m->video, &m->info) < 0 ||
      !m->info.width || !m->info.height || m->info.width > 4096 ||
      m->info.height > 4096)
    goto fail;
  Dav1dSettings s;
  dav1d_default_settings(&s);
  s.n_threads = 4;
  s.frame_size_limit = m->info.width * m->info.height;
  if (dav1d_open(&m->decoder, &s) < 0)
    goto fail;
  *width = m->info.width;
  *height = m->info.height;
  *duration = m->duration / 1e9;
  return m;
fail:
  movie_close(m);
  return NULL;
}

static int packet_for(nestegg *d, unsigned id, nestegg_packet **p) {
  for (;;) {
    int status = nestegg_read_packet(d, p);
    if (status <= 0)
      return status;
    unsigned track;
    int err = nestegg_packet_track(*p, &track);
    if (!err && track == id)
      return 1;
    nestegg_free_packet(*p);
    *p = NULL;
    if (err)
      return -1;
  }
}

void movie_free_audio(int16_t *samples) { free(samples); }
int movie_audio(Movie *m, int16_t **samples) {
  *samples = NULL;
  unsigned tracks;
  if (nestegg_track_count(m->demux, &tracks) < 0)
    return -1;
  if (m->audio == tracks)
    return 0;
  nestegg_audio_params params;
  if (nestegg_track_audio_params(m->demux, m->audio, &params) < 0 ||
      params.channels < 1 || params.channels > 2 ||
      params.codec_delay > 1000000000)
    return -1;
  Reader reader = m->reader;
  nestegg *d = NULL;
  if (init(&d, &reader) < 0)
    return -1;
  int error, result = -1;
  OpusDecoder *opus = opus_decoder_create(48000, 2, &error);
  int capacity = (int)(m->duration * 48000 / 1000000000) + 5760;
  int16_t *pcm = calloc(capacity, 2 * sizeof(int16_t));
  nestegg_packet *p = NULL;
  if (!opus || !pcm)
    goto done;
  int used = 0, skip = (params.codec_delay * 48000 + 500000000) / 1000000000;
  const int delay = skip;
  for (;;) {
    int status = packet_for(d, m->audio, &p);
    if (status < 0)
      goto done;
    if (!status)
      break;
    unsigned count;
    uint64_t pts;
    if (nestegg_packet_count(p, &count) || nestegg_packet_tstamp(p, &pts) ||
        pts > m->duration)
      goto done;
    int at = (int)(pts * 48000 / 1000000000) - delay;
    if (at > used + 48)
      used = at;
    for (unsigned i = 0; i < count; i++) {
      unsigned char *data;
      size_t size;
      if (nestegg_packet_data(p, i, &data, &size) || !size || size > 65535)
        goto done;
      int16_t buffer[5760 * 2];
      int n = opus_decode(opus, data, size, buffer, 5760, 0);
      if (n < 0)
        goto done;
      int offset = skip < n ? skip : n;
      skip -= offset;
      n -= offset;
      if (n > capacity - used)
        goto done;
      memcpy(pcm + used * 2, buffer + offset * 2, n * 2 * sizeof(int16_t));
      used += n;
    }
    int64_t pad = 0;
    if (!nestegg_packet_discard_padding(p, &pad) && pad > 0) {
      if (pad > 120000000)
        goto done;
      used -= (pad * 48000 + 500000000) / 1000000000;
      if (used < 0)
        goto done;
    }
    nestegg_free_packet(p);
    p = NULL;
  }
  if (used) {
    result = used * 2;
    *samples = pcm;
    pcm = NULL;
  }
done:
  if (p)
    nestegg_free_packet(p);
  free(pcm);
  if (opus)
    opus_decoder_destroy(opus);
  nestegg_destroy(d);
  return result;
}

static uint8_t clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : v; }
static int sample(const uint8_t *row, int x, int shift) {
  return shift ? ((const uint16_t *)row)[x] : row[x];
}
// SDR BT.601 or BT.709. Retain extra precision until rounding to RGBA8.
static void rgba(const Movie *m, const Dav1dPicture *p, uint8_t *out) {
  int shift = p->p.bpc - 8;
  int full = m->info.range ? m->info.range == 2 : p->seq_hdr->color_range;
  int hd = m->info.matrix_coefficients == 1 ||
           (m->info.matrix_coefficients == 2 && p->seq_hdr->mtrx == 1);
  int scale = full ? 256 : 298;
  int rv = hd ? (full ? 403 : 459) : (full ? 359 : 409);
  int gu = hd ? (full ? 48 : 55) : (full ? 88 : 100);
  int gv = hd ? (full ? 120 : 136) : (full ? 183 : 208);
  int bu = hd ? (full ? 475 : 541) : (full ? 454 : 516);
  for (int y = 0; y < p->p.h; y++) {
    const uint8_t *l = (uint8_t *)p->data[0] + y * p->stride[0];
    const uint8_t *u = (uint8_t *)p->data[1] + (y / 2) * p->stride[1];
    const uint8_t *v = (uint8_t *)p->data[2] + (y / 2) * p->stride[1];
    for (int x = 0; x < p->p.w; x++) {
      int a = (sample(l, x, shift) - (full ? 0 : 16 << shift)) * scale +
              (128 << shift);
      int b = sample(u, x / 2, shift) - (128 << shift);
      int c = sample(v, x / 2, shift) - (128 << shift);
      *out++ = clamp8((a + rv * c) >> (8 + shift));
      *out++ = clamp8((a - gu * b - gv * c) >> (8 + shift));
      *out++ = clamp8((a + bu * b) >> (8 + shift));
      *out++ = 255;
    }
  }
}

int movie_next(Movie *m, uint8_t *out, double *seconds) {
  for (;;) {
    Dav1dPicture pic = {0};
    int status = dav1d_get_picture(m->decoder, &pic);
    if (!status) {
      int ok = pic.p.layout == DAV1D_PIXEL_LAYOUT_I420 &&
               pic.p.w == (int)m->info.width &&
               pic.p.h == (int)m->info.height &&
               (uint64_t)pic.m.timestamp <= m->duration;
      if (ok) {
        rgba(m, &pic, out);
        *seconds = pic.m.timestamp / 1e9;
      }
      dav1d_picture_unref(&pic);
      return ok ? 1 : -1;
    }
    if (status != DAV1D_ERR(EAGAIN))
      return -1;
    if (m->draining)
      return 0;
    if (!m->pending.sz) {
      nestegg_packet *p = NULL;
      status = packet_for(m->demux, m->video, &p);
      if (status == 0) {
        m->draining = 1;
        continue;
      }
      if (status <= 0)
        return status;
      unsigned char *data;
      size_t size;
      uint64_t pts;
      unsigned count;
      if (nestegg_packet_count(p, &count) || count != 1 ||
          nestegg_packet_data(p, 0, &data, &size) || !size ||
          nestegg_packet_tstamp(p, &pts) || pts > m->duration ||
          !dav1d_data_create(&m->pending, size)) {
        nestegg_free_packet(p);
        return -1;
      }
      memcpy((void *)m->pending.data, data, size);
      m->pending.m.timestamp = pts;
      nestegg_free_packet(p);
    }
    status = dav1d_send_data(m->decoder, &m->pending);
    if (status < 0 && status != DAV1D_ERR(EAGAIN))
      return -1;
  }
}
