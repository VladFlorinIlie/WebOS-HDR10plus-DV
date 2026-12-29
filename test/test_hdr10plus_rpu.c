/* SPDX-License-Identifier: LGPL-2.1-or-later
 * test_hdr10plus_rpu.c -- Exhaustive unit + fuzz + round-trip RPU bitstream
 * tests for SMPTE ST 2094-40 SEI parsing, MDCV/CLLI extraction, PQ12 math,
 * and Dolby Vision Profile 8.1 RPU encoding.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hdr10plus_rpu.h"

/* ---------------- Test bit writer for synthetic ST 2094-40 ---------------- */

typedef struct {
  uint8_t buf[512];
  size_t bit_pos;
} TestBW;

static void
tbw_put (TestBW * w, uint32_t val, unsigned n)
{
  while (n--) {
    uint8_t bit = (uint8_t) ((val >> n) & 1u);
    size_t idx = w->bit_pos >> 3;
    unsigned sh = 7u - (unsigned) (w->bit_pos & 7u);
    if (sh == 7u)
      w->buf[idx] = 0;
    w->buf[idx] |= (uint8_t) (bit << sh);
    w->bit_pos++;
  }
}

static size_t
build_t35_full (uint8_t * out, uint16_t oriented_code, uint8_t num_windows,
    bool atsd_flag, bool amd_flag,
    uint32_t maxscl_r, uint32_t maxscl_g, uint32_t maxscl_b,
    uint32_t avg_rgb, uint32_t pct99)
{
  static const uint8_t pcts[9] = { 1, 5, 10, 25, 50, 75, 90, 95, 99 };
  TestBW w;
  unsigned i, win;

  memset (&w, 0, sizeof w);
  tbw_put (&w, 0xB5u, 8);
  tbw_put (&w, 0x003Cu, 16);
  tbw_put (&w, oriented_code, 16);
  tbw_put (&w, 4u, 8);
  tbw_put (&w, 1u, 8);
  tbw_put (&w, num_windows, 2);

  for (win = 1; win < num_windows; win++) {
    /* 9x16b + 8b + 1b = 153 bits */
    for (i = 0; i < 9; i++)
      tbw_put (&w, 100u + i, 16);
    tbw_put (&w, 45u, 8);
    tbw_put (&w, 0u, 1);
  }

  tbw_put (&w, 400u, 27);
  tbw_put (&w, atsd_flag ? 1u : 0u, 1);
  if (atsd_flag) {
    tbw_put (&w, 2u, 5); /* rows = 2 */
    tbw_put (&w, 3u, 5); /* cols = 3 */
    for (i = 0; i < 6; i++)
      tbw_put (&w, 7u, 4);
  }

  for (win = 0; win < num_windows; win++) {
    uint32_t r = (win == 0) ? maxscl_r : 5000u;
    uint32_t g = (win == 0) ? maxscl_g : 5000u;
    uint32_t b = (win == 0) ? maxscl_b : 5000u;
    uint32_t a = (win == 0) ? avg_rgb : 1000u;
    tbw_put (&w, r, 17);
    tbw_put (&w, g, 17);
    tbw_put (&w, b, 17);
    tbw_put (&w, a, 17);
    tbw_put (&w, 9u, 4);
    for (i = 0; i < 9; i++) {
      uint32_t v = (i == 8) ? pct99 : (pct99 * pcts[i]) / 100u;
      tbw_put (&w, pcts[i], 7);
      tbw_put (&w, (win == 0) ? v : 2000u, 17);
    }
    tbw_put (&w, 12u, 10);
  }

  tbw_put (&w, amd_flag ? 1u : 0u, 1);
  if (amd_flag) {
    tbw_put (&w, 2u, 5);
    tbw_put (&w, 2u, 5);
    for (i = 0; i < 4; i++)
      tbw_put (&w, 5u, 4);
  }

  for (win = 0; win < num_windows; win++) {
    tbw_put (&w, 1u, 1); /* tone_mapping_flag */
    tbw_put (&w, 200u, 12);
    tbw_put (&w, 200u, 12);
    tbw_put (&w, 0u, 4);
  }
  tbw_put (&w, 0u, 1); /* color_saturation_mapping_flag */

  while (w.bit_pos & 7u)
    tbw_put (&w, 0u, 1);
  memcpy (out, w.buf, w.bit_pos / 8u);
  return w.bit_pos / 8u;
}

static size_t
escape_annexb (const uint8_t * src, size_t len, uint8_t * dst)
{
  size_t i, out = 0;
  int zeros = 0;
  for (i = 0; i < len; i++) {
    if (zeros >= 2 && src[i] <= 3u) {
      dst[out++] = 3u;
      zeros = 0;
    }
    dst[out++] = src[i];
    zeros = (src[i] == 0) ? zeros + 1 : 0;
  }
  return out;
}

/* ----------- Independent ETSI GS CCM 001 Profile 8.1 RPU verifier ----------- */

typedef struct {
  const uint8_t *data;
  size_t bits;
  size_t pos;
} TestBR;

static uint32_t
tbr_get (TestBR * r, unsigned n)
{
  uint32_t v = 0;
  assert (r->pos + n <= r->bits);
  while (n--) {
    v = (v << 1) | ((r->data[r->pos >> 3] >> (7u - (r->pos & 7u))) & 1u);
    r->pos++;
  }
  return v;
}

static uint32_t
tbr_ue (TestBR * r)
{
  unsigned z = 0;
  while (tbr_get (r, 1) == 0) {
    z++;
    assert (z < 31);
  }
  return ((1u << z) - 1u) + (z ? tbr_get (r, z) : 0u);
}

static int32_t
tbr_se (TestBR * r)
{
  uint32_t u = tbr_ue (r);
  return (u & 1u) ? (int32_t) ((u + 1u) / 2u) : -(int32_t) (u / 2u);
}

static uint32_t
ref_crc32 (const uint8_t * data, size_t size)
{
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < size; i++) {
    crc ^= (uint32_t) data[i] << 24;
    for (int b = 0; b < 8; b++)
      crc = (crc << 1) ^ ((crc & 0x80000000u) ? 0x04C11DB7u : 0u);
  }
  return crc;
}

static void
verify_p81_nalu_structure (const uint8_t * nalu, size_t len, const DoviP81Params * exp)
{
  uint8_t rbsp[256];
  size_t rbsp_len = 0;
  int zeros = 0;

  assert (len >= 80 && len < sizeof rbsp);
  assert (nalu[0] == 0x7C && nalu[1] == 0x01);

  /* Verify Annex-B escaping is legal and unescape */
  for (size_t i = 2; i < len; i++) {
    if (i + 2 < len) {
      assert (!(nalu[i] == 0 && nalu[i + 1] == 0 && nalu[i + 2] <= 2));
      if (nalu[i] == 0 && nalu[i + 1] == 0 && nalu[i + 2] == 3)
        assert (i + 3 < len && nalu[i + 3] <= 3);
    }
    if (zeros >= 2 && nalu[i] == 3) {
      zeros = 0;
      continue;
    }
    rbsp[rbsp_len++] = nalu[i];
    zeros = (nalu[i] == 0) ? zeros + 1 : 0;
  }

  assert (rbsp[0] == 0x19);
  assert (rbsp[rbsp_len - 1] == 0x80);
  uint32_t got_crc = ((uint32_t) rbsp[rbsp_len - 5] << 24)
      | ((uint32_t) rbsp[rbsp_len - 4] << 16)
      | ((uint32_t) rbsp[rbsp_len - 3] << 8)
      | (uint32_t) rbsp[rbsp_len - 2];
  assert (got_crc == ref_crc32 (rbsp + 1, rbsp_len - 6));

  TestBR r = { rbsp + 1, (rbsp_len - 6) * 8u, 0 };
  assert (tbr_get (&r, 6) == 2);          /* rpu_type */
  assert (tbr_get (&r, 11) == 18);        /* rpu_format */
  assert (tbr_get (&r, 4) == 1);          /* vdr_rpu_profile = 1 (P8) */
  assert (tbr_get (&r, 4) == 0);          /* vdr_rpu_level */
  assert (tbr_get (&r, 1) == 1);          /* vdr_seq_info_present_flag */
  assert (tbr_get (&r, 1) == 0);          /* chroma_resampling */
  assert (tbr_get (&r, 2) == 0);          /* coefficient_data_type */
  assert (tbr_ue (&r) == 23);             /* coefficient_log2_denom */
  assert (tbr_get (&r, 2) == 1);          /* vdr_rpu_normalized_idc */
  assert (tbr_get (&r, 1) == 0);          /* bl_video_full_range_flag */
  assert (tbr_ue (&r) == 2);              /* bl_bit_depth_minus8 */
  assert (tbr_ue (&r) == 2);              /* el_bit_depth_minus8 */
  assert (tbr_ue (&r) == 4);              /* vdr_bit_depth_minus8 */
  assert (tbr_get (&r, 1) == 0);          /* spatial_resampling */
  assert (tbr_get (&r, 3) == 0);          /* reserved_zero_3bits */
  assert (tbr_get (&r, 1) == 0);          /* el_spatial_resampling */
  assert (tbr_get (&r, 1) == 1);          /* disable_residual_flag */
  assert (tbr_get (&r, 1) == 1);          /* vdr_dm_metadata_present_flag */
  assert (tbr_get (&r, 1) == 0);          /* use_prev_vdr_rpu_flag */

  /* Identity mapping */
  assert (tbr_ue (&r) == 0 && tbr_ue (&r) == 0 && tbr_ue (&r) == 0);
  for (int c = 0; c < 3; c++) {
    assert (tbr_ue (&r) == 0);
    assert (tbr_get (&r, 10) == 0);
    assert (tbr_get (&r, 10) == 1023);
  }
  assert (tbr_ue (&r) == 0 && tbr_ue (&r) == 0);
  for (int c = 0; c < 3; c++) {
    assert (tbr_ue (&r) == 0 && tbr_ue (&r) == 0 && tbr_get (&r, 1) == 0);
    assert (tbr_se (&r) == 0 && tbr_get (&r, 23) == 0);
    assert (tbr_se (&r) == 1 && tbr_get (&r, 23) == 0);
  }

  /* VdrDmData */
  assert (tbr_ue (&r) == 0 && tbr_ue (&r) == 0);
  assert (tbr_ue (&r) == (exp->scene_refresh ? 1u : 0u));
  for (int i = 0; i < 9; i++) tbr_get (&r, 16);
  for (int i = 0; i < 3; i++) tbr_get (&r, 32);
  for (int i = 0; i < 9; i++) tbr_get (&r, 16);
  assert (tbr_get (&r, 16) == 65535);
  assert (tbr_get (&r, 16) == 0 && tbr_get (&r, 16) == 0 && tbr_get (&r, 32) == 0);
  assert (tbr_get (&r, 5) == 12 && tbr_get (&r, 2) == 0 && tbr_get (&r, 2) == 0 && tbr_get (&r, 2) == 1);
  uint32_t smin = tbr_get (&r, 12);
  uint32_t smax = tbr_get (&r, 12);
  assert (smin <= 4095 && smax >= 2081 && smax <= 4095);
  assert (tbr_get (&r, 10) == 42);

  /* CMv2.9 extension blocks */
  assert (tbr_ue (&r) == 3);
  while (r.pos & 7u)
    assert (tbr_get (&r, 1) == 0);

  /* L1 */
  assert (tbr_ue (&r) == 5 && tbr_get (&r, 8) == 1);
  assert (tbr_get (&r, 12) == exp->min_pq);
  assert (tbr_get (&r, 12) == exp->max_pq);
  assert (tbr_get (&r, 12) == exp->avg_pq);
  assert (tbr_get (&r, 4) == 0);

  /* L5 */
  assert (tbr_ue (&r) == 7 && tbr_get (&r, 8) == 5);
  assert (tbr_get (&r, 13) == exp->l5_left);
  assert (tbr_get (&r, 13) == exp->l5_right);
  assert (tbr_get (&r, 13) == exp->l5_top);
  assert (tbr_get (&r, 13) == exp->l5_bottom);
  assert (tbr_get (&r, 4) == 0);

  /* L6 */
  assert (tbr_ue (&r) == 8 && tbr_get (&r, 8) == 6);
  assert (tbr_get (&r, 16) == (exp->l6_max_dml ? exp->l6_max_dml : 1000u));
  assert (tbr_get (&r, 16) == (exp->l6_min_dml ? exp->l6_min_dml : 1u));
  assert (tbr_get (&r, 16) == exp->l6_max_cll);
  assert (tbr_get (&r, 16) == exp->l6_max_fall);

  while (r.pos & 7u)
    assert (tbr_get (&r, 1) == 0);
  assert (r.pos == r.bits);
}

/* ------------------------------- Test cases ------------------------------- */

static void
test_pq12 (void)
{
  assert (hdr10plus_nits_to_pq12 (-5.0) == 0);
  assert (hdr10plus_nits_to_pq12 (0.0) == 0);
  assert (hdr10plus_nits_to_pq12 (0.005) == 62);
  assert (hdr10plus_nits_to_pq12 (100.0) == 2081);
  assert (hdr10plus_nits_to_pq12 (1000.0) == 3079);
  assert (hdr10plus_nits_to_pq12 (2000.0) == 3388);
  assert (hdr10plus_nits_to_pq12 (4000.0) == 3696);
  assert (hdr10plus_nits_to_pq12 (10000.0) == 4095);
  assert (hdr10plus_nits_to_pq12 (99999.0) == 4095);

  uint16_t prev = 0;
  for (int n = 0; n <= 10000; n += 25) {
    uint16_t cur = hdr10plus_nits_to_pq12 ((double) n);
    assert (cur >= prev);
    prev = cur;
  }
  printf ("PASS: test_pq12 (reference + monotonicity)\n");
}

static void
test_sei_and_rpu (const char * dump_path)
{
  uint8_t t35[256];
  size_t t35_len = build_t35_full (t35, 0x0001u, 1, false, false,
      12000, 15000, 9000, 1800, 16500);

  uint8_t rbsp[512];
  size_t p = 0;

  /* MDCV (137): 4000 nits / 0.0050 nits */
  rbsp[p++] = 137; rbsp[p++] = 24;
  memset (rbsp + p, 0, 16); p += 16;
  rbsp[p++] = 0x02; rbsp[p++] = 0x62; rbsp[p++] = 0x5A; rbsp[p++] = 0x00;
  rbsp[p++] = 0x00; rbsp[p++] = 0x00; rbsp[p++] = 0x00; rbsp[p++] = 0x32;

  /* CLLI (144): MaxCLL=1650, MaxFALL=420 */
  rbsp[p++] = 144; rbsp[p++] = 4;
  rbsp[p++] = (1650 >> 8) & 0xFF; rbsp[p++] = 1650 & 0xFF;
  rbsp[p++] = (420 >> 8) & 0xFF;  rbsp[p++] = 420 & 0xFF;

  /* Unrelated user_data_unregistered (type 5) containing 00 00 00 to stress escaping */
  rbsp[p++] = 5; rbsp[p++] = 4;
  rbsp[p++] = 0x00; rbsp[p++] = 0x00; rbsp[p++] = 0x00; rbsp[p++] = 0x01;

  /* T.35 HDR10+ (type 4) */
  rbsp[p++] = 4; rbsp[p++] = (uint8_t) t35_len;
  memcpy (rbsp + p, t35, t35_len); p += t35_len;
  rbsp[p++] = 0x80;

  uint8_t nalu[700];
  nalu[0] = (39u << 1); nalu[1] = 0x01;
  size_t esc_len = escape_annexb (rbsp, p, nalu + 2);

  Hdr10PlusMeta meta;
  Hdr10StaticMeta smeta;
  memset (&smeta, 0, sizeof smeta);

  assert (hdr10plus_parse_sei_nalu (nalu, 2 + esc_len, &meta, &smeta));
  assert (meta.maxscl[0] == 12000 && meta.maxscl[1] == 15000 && meta.maxscl[2] == 9000);
  assert (meta.average_maxrgb == 1800);
  assert (smeta.has_mdcv && smeta.max_mastering_nits == 4000 && smeta.min_mastering_0001 == 50);
  assert (smeta.has_clli && smeta.max_cll == 1650 && smeta.max_fall == 420);

  Hdr10PlusPeakSource modes[5] = {
    HDR10PLUS_PEAK_AUTO, HDR10PLUS_PEAK_MAXSCL,
    HDR10PLUS_PEAK_HISTOGRAM, HDR10PLUS_PEAK_HISTOGRAM99,
    HDR10PLUS_PEAK_MAXSCL_LUMA
  };
  for (int i = 0; i < 5; i++) {
    assert (hdr10plus_peak_source_from_str (hdr10plus_peak_source_name (modes[i])) == modes[i]);
    DoviP81Params dp;
    uint8_t rpu[HDR10PLUS_MAX_RPU_BYTES];
    hdr10plus_to_dovi_params (&meta, &smeta, modes[i], (i % 2) == 0, &dp);
    size_t rlen = hdr10plus_encode_dovi_p81_nalu (&dp, rpu, sizeof rpu);
    verify_p81_nalu_structure (rpu, rlen, &dp);
    if (i == 0 && dump_path) {
      FILE *fp = fopen (dump_path, "wb");
      assert (fp != NULL);
      uint8_t sc[4] = { 0, 0, 0, 1 };
      fwrite (sc, 1, 4, fp);
      fwrite (rpu, 1, rlen, fp);
      fclose (fp);
    }
  }
  printf ("PASS: test_sei_and_rpu (all 5 peak modes + bitstream round-trip)\n");
}

static void
test_multiwindow_and_oriented_code_3 (void)
{
  uint8_t t35[512];
  Hdr10PlusMeta meta;
  DoviP81Params dp;
  uint8_t rpu[HDR10PLUS_MAX_RPU_BYTES];

  /* 3 windows + actual targeted/mastering peak luminance tables + oriented code 0x0003 */
  size_t len = build_t35_full (t35, 0x0003u, 3, true, true,
      25000, 30000, 18000, 4200, 28000);
  assert (hdr10plus_parse_t35 (t35, len, &meta));
  assert (meta.num_windows == 3);
  assert (meta.provider_oriented_code == 0x0003u);
  assert (meta.maxscl[1] == 30000 && meta.average_maxrgb == 4200);
  assert (meta.tone_mapping_flag == true);

  hdr10plus_to_dovi_params (&meta, NULL, HDR10PLUS_PEAK_AUTO, true, &dp);
  size_t rlen = hdr10plus_encode_dovi_p81_nalu (&dp, rpu, sizeof rpu);
  verify_p81_nalu_structure (rpu, rlen, &dp);
  printf ("PASS: test_multiwindow_and_oriented_code_3\n");
}

static void
test_clamping_and_buffer_bounds (void)
{
  uint8_t t35[256];
  size_t len = build_t35_full (t35, 0x0001u, 1, false, false, 100, 100, 100, 5, 120);
  Hdr10PlusMeta meta;
  DoviP81Params dp;
  uint8_t rpu[HDR10PLUS_MAX_RPU_BYTES];

  assert (hdr10plus_parse_t35 (t35, len, &meta));
  hdr10plus_to_dovi_params (&meta, NULL, HDR10PLUS_PEAK_AUTO, false, &dp);
  assert (dp.min_pq == 0 && dp.max_pq == 2081 && dp.avg_pq == 819);

  size_t full_len = hdr10plus_encode_dovi_p81_nalu (&dp, rpu, sizeof rpu);
  verify_p81_nalu_structure (rpu, full_len, &dp);

  /* Every undersized buffer capacity must cleanly return 0 without writing OOB */
  for (size_t cap = 0; cap < full_len; cap++) {
    uint8_t *small = cap ? malloc (cap) : NULL;
    assert (hdr10plus_encode_dovi_p81_nalu (&dp, small, cap) == 0);
    free (small);
  }

  /* Extreme bright scene (avg >= max) must clamp avg_pq to max_pq - 1 */
  len = build_t35_full (t35, 0x0001u, 1, false, false, 100000, 100000, 100000, 100000, 100000);
  assert (hdr10plus_parse_t35 (t35, len, &meta));
  hdr10plus_to_dovi_params (&meta, NULL, HDR10PLUS_PEAK_AUTO, true, &dp);
  assert (dp.max_pq == 4095 && dp.avg_pq == 4094);
  full_len = hdr10plus_encode_dovi_p81_nalu (&dp, rpu, sizeof rpu);
  verify_p81_nalu_structure (rpu, full_len, &dp);
  printf ("PASS: test_clamping_and_buffer_bounds\n");
}

static void
test_malformed_and_fuzz (void)
{
  Hdr10PlusMeta meta;
  Hdr10StaticMeta smeta;
  uint8_t valid[256];
  size_t valid_len = build_t35_full (valid, 0x0001u, 1, false, false,
      10000, 10000, 10000, 1500, 10000);

  /* Wrong provider code (Dolby 0x003B instead of Samsung 0x003C) */
  uint8_t dolby_t35[256];
  memcpy (dolby_t35, valid, valid_len);
  dolby_t35[2] = 0x3Bu;
  assert (!hdr10plus_parse_t35 (dolby_t35, valid_len, &meta));

  /* Every truncated prefix of a valid T.35 must fail safely */
  for (size_t trunc = 0; trunc < 20; trunc++) {
    assert (!hdr10plus_parse_t35 (valid, trunc, &meta));
  }

  /* Non-PREFIX_SEI NAL unit type (type 40 SUFFIX_SEI) rejected */
  uint8_t suffix_sei[32] = { 40u << 1, 0x01, 4, 20 };
  assert (!hdr10plus_parse_sei_nalu (suffix_sei, sizeof suffix_sei, &meta, &smeta));

  /* Deterministic fuzz over 2,000 malformed SEI buffers (no crashes under ASan/UBSan) */
  uint32_t seed = 0x12345678u;
  for (int iter = 0; iter < 2000; iter++) {
    uint8_t buf[128];
    seed = seed * 1664525u + 1013904223u;
    size_t sz = seed % sizeof buf;
    for (size_t j = 0; j < sz; j++) {
      seed = seed * 1664525u + 1013904223u;
      buf[j] = (uint8_t) (seed >> 24);
    }
    if (sz >= 2 && (iter & 1)) {
      buf[0] = (39u << 1);
      buf[1] = 0x01;
    }
    memset (&smeta, 0, sizeof smeta);
    (void) hdr10plus_parse_sei_nalu (buf, sz, &meta, &smeta);
    (void) hdr10plus_parse_t35 (buf, sz, &meta);
  }
  printf ("PASS: test_malformed_and_fuzz (2000 fuzz iterations)\n");
}

static void
test_peak_heuristics_and_edge_cases (void)
{
  Hdr10PlusMeta m;
  DoviP81Params dp;

  /* 1. Unsorted dist[] with 99% NOT last and 100% last: HISTOGRAM99 must pick 99% */
  memset (&m, 0, sizeof m);
  m.maxscl[0] = 18000; m.maxscl[1] = 16000; m.maxscl[2] = 12000;
  m.average_maxrgb = 2000;
  m.num_dist_percentiles = 4;
  m.dist[0].percentage = 95;  m.dist[0].percentile = 11000;
  m.dist[1].percentage = 99;  m.dist[1].percentile = 14000;
  m.dist[2].percentage = 50;  m.dist[2].percentile = 4000;
  m.dist[3].percentage = 100; m.dist[3].percentile = 22000;

  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_HISTOGRAM99, false, &dp);
  assert (dp.max_pq == hdr10plus_nits_to_pq12 (1400.0));

  /* Coherent 99% <= maxscl_max (14000 <= 18000): AUTO selects 14000 */
  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_AUTO, false, &dp);
  assert (dp.max_pq == hdr10plus_nits_to_pq12 (1400.0));

  /* 2. Non-99% unsorted dist[]: HISTOGRAM99 falls back to highest percentage <= 99 (95% = 12000) */
  memset (&m, 0, sizeof m);
  m.maxscl[0] = 15000; m.maxscl[1] = 15000; m.maxscl[2] = 15000;
  m.average_maxrgb = 1500;
  m.num_dist_percentiles = 4;
  m.dist[0].percentage = 25;  m.dist[0].percentile = 3000;
  m.dist[1].percentage = 95;  m.dist[1].percentile = 12000;
  m.dist[2].percentage = 75;  m.dist[2].percentile = 8000;
  m.dist[3].percentage = 100; m.dist[3].percentile = 19000;

  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_HISTOGRAM99, false, &dp);
  assert (dp.max_pq == hdr10plus_nits_to_pq12 (1200.0));

  /* 3. Outlier hist_max / hist99 > maxscl_max in AUTO: must clamp to maxscl_max (15000) */
  memset (&m, 0, sizeof m);
  m.maxscl[0] = 12000; m.maxscl[1] = 15000; m.maxscl[2] = 9000;
  m.average_maxrgb = 1800;
  m.num_dist_percentiles = 2;
  m.dist[0].percentage = 99;  m.dist[0].percentile = 45000;
  m.dist[1].percentage = 100; m.dist[1].percentile = 80000;

  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_AUTO, false, &dp);
  assert (dp.max_pq == hdr10plus_nits_to_pq12 (1500.0));

  /* Explicit HISTOGRAM still honors raw histogram max (80000) */
  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_HISTOGRAM, false, &dp);
  assert (dp.max_pq == hdr10plus_nits_to_pq12 (8000.0));

  /* 4. Empty dist[] falls back cleanly to maxscl_max across AUTO/HISTOGRAM/HISTOGRAM99 */
  memset (&m, 0, sizeof m);
  m.maxscl[0] = 8000; m.maxscl[1] = 12500; m.maxscl[2] = 6000;
  m.average_maxrgb = 1200;
  m.num_dist_percentiles = 0;

  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_AUTO, false, &dp);
  assert (dp.max_pq == hdr10plus_nits_to_pq12 (1250.0));
  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_HISTOGRAM, false, &dp);
  assert (dp.max_pq == hdr10plus_nits_to_pq12 (1250.0));
  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_HISTOGRAM99, false, &dp);
  assert (dp.max_pq == hdr10plus_nits_to_pq12 (1250.0));

  /* 5. All-zero maxscl[0..2] with valid dist[] falls back cleanly in LUMA / MAXSCL / AUTO */
  memset (&m, 0, sizeof m);
  m.average_maxrgb = 1000;
  m.num_dist_percentiles = 2;
  m.dist[0].percentage = 90; m.dist[0].percentile = 9000;
  m.dist[1].percentage = 99; m.dist[1].percentile = 16000;

  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_MAXSCL_LUMA, false, &dp);
  assert (dp.max_pq == hdr10plus_nits_to_pq12 (1600.0));
  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_MAXSCL, false, &dp);
  assert (dp.max_pq == hdr10plus_nits_to_pq12 (1600.0));
  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_AUTO, false, &dp);
  assert (dp.max_pq == hdr10plus_nits_to_pq12 (1600.0));

  /* 6. Fractional 0.1-nit precision preserved (2.5 nits -> exact PQ12, not rounded to 3.0) */
  memset (&m, 0, sizeof m);
  m.maxscl[0] = 10000; m.average_maxrgb = 25; /* 2.5 nits */
  hdr10plus_to_dovi_params (&m, NULL, HDR10PLUS_PEAK_MAXSCL, false, &dp);
  assert (dp.avg_pq == hdr10plus_nits_to_pq12 (2.5));

  /* 7. Duplicate T.35 ptype == 4 payloads in one SEI NALU: first valid ST 2094-40 wins */
  {
    uint8_t t1[128], t2[128], rbsp[320], nalu[400];
    size_t l1 = build_t35_full (t1, 0x0001u, 1, false, false, 11000, 11000, 11000, 1100, 11000);
    size_t l2 = build_t35_full (t2, 0x0001u, 1, false, false, 33000, 33000, 33000, 3300, 33000);
    size_t p = 0;
    rbsp[p++] = 4; rbsp[p++] = (uint8_t) l1; memcpy (rbsp + p, t1, l1); p += l1;
    rbsp[p++] = 4; rbsp[p++] = (uint8_t) l2; memcpy (rbsp + p, t2, l2); p += l2;
    rbsp[p++] = 0x80;
    nalu[0] = (39u << 1); nalu[1] = 0x01;
    size_t esc = escape_annexb (rbsp, p, nalu + 2);
    Hdr10PlusMeta parsed;
    assert (hdr10plus_parse_sei_nalu (nalu, 2 + esc, &parsed, NULL));
    assert (parsed.maxscl[0] == 11000 && parsed.average_maxrgb == 1100);
  }

  /* 8. Case-insensitive peak source parsing & safe fallback */
  assert (hdr10plus_peak_source_from_str ("AUTO") == HDR10PLUS_PEAK_AUTO);
  assert (hdr10plus_peak_source_from_str ("MaxSCL") == HDR10PLUS_PEAK_MAXSCL);
  assert (hdr10plus_peak_source_from_str ("HISTOGRAM") == HDR10PLUS_PEAK_HISTOGRAM);
  assert (hdr10plus_peak_source_from_str ("Histogram99") == HDR10PLUS_PEAK_HISTOGRAM99);
  assert (hdr10plus_peak_source_from_str ("hist99") == HDR10PLUS_PEAK_HISTOGRAM99);
  assert (hdr10plus_peak_source_from_str ("LUMA") == HDR10PLUS_PEAK_MAXSCL_LUMA);
  assert (hdr10plus_peak_source_from_str ("MaxSCL-Luma") == HDR10PLUS_PEAK_MAXSCL_LUMA);
  assert (hdr10plus_peak_source_from_str ("") == HDR10PLUS_PEAK_AUTO);
  assert (hdr10plus_peak_source_from_str (NULL) == HDR10PLUS_PEAK_AUTO);
  assert (hdr10plus_peak_source_from_str ("bogus") == HDR10PLUS_PEAK_AUTO);

  printf ("PASS: test_peak_heuristics_and_edge_cases\n");
}

int
main (int argc, char ** argv)
{
  test_pq12 ();
  test_sei_and_rpu (argc > 1 ? argv[1] : NULL);
  test_multiwindow_and_oriented_code_3 ();
  test_clamping_and_buffer_bounds ();
  test_malformed_and_fuzz ();
  test_peak_heuristics_and_edge_cases ();
  printf ("ALL C UNIT & FUZZ TESTS PASSED\n");
  return 0;
}
