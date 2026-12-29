/* SPDX-License-Identifier: LGPL-2.1-or-later
 * hdr10plus_rpu.c -- SMPTE ST 2094-40 (HDR10+) SEI parser & Dolby Vision
 * Profile 8.1 RPU (NAL_UNSPEC62) encoder.
 */
#include "hdr10plus_rpu.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* --------------------------------------------------------- bit reader / writer */

typedef struct {
  const uint8_t *data;
  size_t bit_len;
  size_t pos;
  bool overflow;
} BitReader;

static uint32_t
br_read (BitReader * r, unsigned n)
{
  uint32_t val = 0;

  if (n == 0)
    return 0;
  if (r->pos + n > r->bit_len) {
    r->overflow = true;
    r->pos = r->bit_len;
    return 0;
  }
  while (n--) {
    uint8_t byte = r->data[r->pos >> 3];
    uint8_t bit = (byte >> (7u - (r->pos & 7u))) & 1u;
    val = (val << 1) | bit;
    r->pos++;
  }
  return val;
}

static void
br_skip (BitReader * r, size_t n)
{
  if (n > r->bit_len - r->pos) {
    r->overflow = true;
    r->pos = r->bit_len;
    return;
  }
  r->pos += n;
}

typedef struct {
  uint8_t *data;
  size_t cap_bytes;
  size_t bit_pos;
  bool overflow;
} BitWriter;

static void
bw_put (BitWriter * w, uint64_t val, unsigned n)
{
  if (n == 0)
    return;
  if (w->bit_pos + n > w->cap_bytes * 8u) {
    w->overflow = true;
    return;
  }
  while (n--) {
    uint8_t bit = (uint8_t) ((val >> n) & 1u);
    size_t byte_idx = w->bit_pos >> 3;
    unsigned shift = 7u - (unsigned) (w->bit_pos & 7u);
    if (shift == 7u)
      w->data[byte_idx] = 0;
    w->data[byte_idx] |= (uint8_t) (bit << shift);
    w->bit_pos++;
  }
}

static void
bw_put_ue (BitWriter * w, uint64_t val)
{
  uint64_t code = val + 1u;
  unsigned bits = 0;
  uint64_t tmp = code;

  while (tmp > 1u) {
    tmp >>= 1;
    bits++;
  }
  bw_put (w, 0, bits);
  bw_put (w, code, bits + 1u);
}

static void
bw_put_se (BitWriter * w, int64_t val)
{
  uint64_t mapped;

  if (val <= 0) {
    /* Compute |val| in unsigned arithmetic to avoid signed overflow UB on INT64_MIN. */
    uint64_t mag = (val == 0) ? 0u : ((uint64_t) (-(val + 1)) + 1u);
    mapped = mag << 1;
  } else {
    mapped = ((uint64_t) val << 1) - 1u;
  }
  bw_put_ue (w, mapped);
}

static void
bw_align (BitWriter * w)
{
  unsigned rem = (unsigned) (w->bit_pos & 7u);
  if (rem != 0)
    bw_put (w, 0, 8u - rem);
}

/* --------------------------------------------------------------- ST 2084 PQ */

uint16_t
hdr10plus_nits_to_pq12 (double nits)
{
  static const double m1 = 2610.0 / 16384.0;
  static const double m2 = (2523.0 / 4096.0) * 128.0;
  static const double c1 = 3424.0 / 4096.0;
  static const double c2 = (2413.0 / 4096.0) * 32.0;
  static const double c3 = (2392.0 / 4096.0) * 32.0;
  double y, ym, pq, scaled;

  if (nits <= 0.0)
    return 0;
  if (nits >= 10000.0)
    return 4095;
  y = nits / 10000.0;
  ym = pow (y, m1);
  pq = pow ((c1 + c2 * ym) / (1.0 + c3 * ym), m2);
  scaled = floor (pq * 4095.0 + 0.5);
  if (scaled < 0.0)
    return 0;
  if (scaled > 4095.0)
    return 4095;
  return (uint16_t) scaled;
}

/* -------------------------------------------------- SMPTE ST 2094-40 parser */

bool
hdr10plus_parse_t35 (const uint8_t * data, size_t size, Hdr10PlusMeta * out)
{
  BitReader r;
  Hdr10PlusMeta m;
  unsigned w, i;
  uint32_t max_lum;
  bool atsd_flag;

  if (!data || size < 16 || !out)
    return false;

  memset (&m, 0, sizeof m);
  r.data = data;
  r.bit_len = size * 8u;
  r.pos = 0;
  r.overflow = false;

  m.country_code = (uint8_t) br_read (&r, 8);
  m.provider_code = (uint16_t) br_read (&r, 16);
  m.provider_oriented_code = (uint16_t) br_read (&r, 16);
  m.application_identifier = (uint8_t) br_read (&r, 8);
  m.application_version = (uint8_t) br_read (&r, 8);

  if (r.overflow)
    return false;
  if (m.country_code != 0xB5u || m.provider_code != 0x003Cu)
    return false;
  if (m.provider_oriented_code != 0x0001u && m.provider_oriented_code != 0x0003u)
    return false;
  if (m.application_identifier != 4u || m.application_version > 1u)
    return false;

  m.num_windows = (uint8_t) br_read (&r, 2);
  if (r.overflow || m.num_windows < 1u || m.num_windows > 3u)
    return false;

  for (w = 1; w < m.num_windows; w++)
    br_skip (&r, 153u);         /* 9*16 + 8 + 1 bits per extra processing window */

  max_lum = br_read (&r, 27);
  m.target_max_luminance = max_lum;

  atsd_flag = br_read (&r, 1) != 0;
  if (atsd_flag) {
    unsigned rows = br_read (&r, 5);
    unsigned cols = br_read (&r, 5);
    if (r.overflow)
      return false;
    br_skip (&r, (size_t) rows * (size_t) cols * 4u);
  }

  for (w = 0; w < m.num_windows; w++) {
    uint32_t scl[3];
    uint32_t avg;
    uint8_t npct;
    uint16_t fbp;

    scl[0] = br_read (&r, 17);
    scl[1] = br_read (&r, 17);
    scl[2] = br_read (&r, 17);
    avg = br_read (&r, 17);
    npct = (uint8_t) br_read (&r, 4);

    if (w == 0) {
      m.maxscl[0] = scl[0];
      m.maxscl[1] = scl[1];
      m.maxscl[2] = scl[2];
      m.average_maxrgb = avg;
      m.num_dist_percentiles = npct > HDR10PLUS_MAX_DIST_PERCENTILES
          ? HDR10PLUS_MAX_DIST_PERCENTILES : npct;
    }

    for (i = 0; i < npct; i++) {
      uint8_t pct = (uint8_t) br_read (&r, 7);
      uint32_t val = br_read (&r, 17);
      if (w == 0 && i < HDR10PLUS_MAX_DIST_PERCENTILES) {
        m.dist[i].percentage = pct;
        m.dist[i].percentile = val;
      }
    }

    fbp = (uint16_t) br_read (&r, 10);
    if (w == 0)
      m.fraction_bright_pixels = fbp;
  }

  if (r.overflow)
    return false;

  /* Optional mastering display actual peak luminance table + tone mapping flag */
  if (r.pos < r.bit_len) {
    bool md_flag = br_read (&r, 1) != 0;
    if (md_flag) {
      unsigned rows = br_read (&r, 5);
      unsigned cols = br_read (&r, 5);
      if (r.overflow)
        return false;
      br_skip (&r, (size_t) rows * (size_t) cols * 4u);
    }
    if (!r.overflow && r.pos < r.bit_len) {
      m.tone_mapping_flag = br_read (&r, 1) != 0;
    }
  }

  /* Sanity clamp: ST 2094-40 luminance values are in [0, 100000] (0.1 nit units). */
  if (m.average_maxrgb > 100000u)
    m.average_maxrgb = 100000u;
  for (i = 0; i < 3; i++) {
    if (m.maxscl[i] > 100000u)
      m.maxscl[i] = 100000u;
  }
  for (i = 0; i < m.num_dist_percentiles; i++) {
    if (m.dist[i].percentile > 100000u)
      m.dist[i].percentile = 100000u;
  }

  *out = m;
  return true;
}

/* Remove Annex-B emulation prevention bytes (00 00 03 -> 00 00). */
static size_t
unescape_rbsp (const uint8_t * src, size_t src_len, uint8_t * dst)
{
  size_t i, out = 0;
  int zeros = 0;

  for (i = 0; i < src_len; i++) {
    uint8_t b = src[i];
    if (zeros >= 2 && b == 0x03u) {
      zeros = 0;
      continue;
    }
    dst[out++] = b;
    zeros = (b == 0x00u) ? (zeros + 1) : 0;
  }
  return out;
}

static uint16_t
read_be16 (const uint8_t * p)
{
  return (uint16_t) (((uint16_t) p[0] << 8) | p[1]);
}

static uint32_t
read_be32 (const uint8_t * p)
{
  return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16)
      | ((uint32_t) p[2] << 8) | p[3];
}

bool
hdr10plus_parse_sei_nalu (const uint8_t * nalu, size_t nalu_size,
    Hdr10PlusMeta * hdr10plus_out, Hdr10StaticMeta * static_io)
{
  uint8_t stack_buf[1024];
  uint8_t *rbsp = stack_buf;
  size_t rbsp_len, pos = 0;
  bool found_hdr10plus = false;

  if (!nalu || nalu_size < 4)
    return false;
  if (((nalu[0] >> 1) & 0x3Fu) != 39u)  /* PREFIX_SEI_NUT */
    return false;

  if (nalu_size - 2 > sizeof stack_buf) {
    rbsp = malloc (nalu_size - 2);
    if (!rbsp)
      return false;
  }

  rbsp_len = unescape_rbsp (nalu + 2, nalu_size - 2, rbsp);

  while (pos < rbsp_len) {
    uint32_t ptype = 0, psize = 0;

    /* RBSP trailing stop bit (0x80) ends the SEI NAL unit. */
    if (rbsp[pos] == 0x80u && pos + 1 >= rbsp_len)
      break;

    while (pos < rbsp_len && rbsp[pos] == 0xFFu) {
      ptype += 255u;
      pos++;
    }
    if (pos >= rbsp_len)
      break;
    ptype += rbsp[pos++];

    while (pos < rbsp_len && rbsp[pos] == 0xFFu) {
      psize += 255u;
      pos++;
    }
    if (pos >= rbsp_len)
      break;
    psize += rbsp[pos++];

    if (psize > rbsp_len - pos)
      break;

    if (ptype == 4u && hdr10plus_out && !found_hdr10plus) {
      /* Keep the first valid ST 2094-40 payload in the SEI NAL unit (subsequent
       * T.35 payloads may be non-HDR10+ data or duplicate vendor messages). */
      Hdr10PlusMeta parsed;
      if (hdr10plus_parse_t35 (rbsp + pos, psize, &parsed)) {
        *hdr10plus_out = parsed;
        found_hdr10plus = true;
      }
    } else if (ptype == 137u && static_io && psize >= 24u) {
      /* Mastering Display Colour Volume (ST 2086) */
      uint32_t max_raw = read_be32 (rbsp + pos + 16);
      uint32_t min_raw = read_be32 (rbsp + pos + 20);
      uint32_t max_nits = (max_raw + 5000u) / 10000u;
      if (max_nits > 0 && max_nits <= 10000u) {
        static_io->has_mdcv = true;
        static_io->max_mastering_nits = (uint16_t) max_nits;
        static_io->min_mastering_0001 = (min_raw > 10000u) ? 10000u : (uint16_t) min_raw;
      }
    } else if (ptype == 144u && static_io && psize >= 4u) {
      /* Content Light Level Info */
      uint16_t cll = read_be16 (rbsp + pos);
      uint16_t fall = read_be16 (rbsp + pos + 2);
      static_io->has_clli = true;
      static_io->max_cll = (cll > 10000u) ? 10000u : cll;
      static_io->max_fall = (fall > 10000u) ? 10000u : fall;
    }

    pos += psize;
  }

  if (rbsp != stack_buf)
    free (rbsp);
  return found_hdr10plus;
}

/* ------------------------------------------- HDR10+ -> DV Profile 8.1 L1/L6 */

static double
peak_nits_from_meta (const Hdr10PlusMeta * m, Hdr10PlusPeakSource src)
{
  uint32_t maxscl_max = m->maxscl[0];
  uint32_t hist_max = 0;
  uint32_t hist99 = 0;
  bool has_exact_99 = false;
  uint8_t best_pct_le99 = 0;
  bool has_le99 = false;
  unsigned i;

  if (m->maxscl[1] > maxscl_max)
    maxscl_max = m->maxscl[1];
  if (m->maxscl[2] > maxscl_max)
    maxscl_max = m->maxscl[2];

  /* Search distribution_maxrgb explicitly by percentage (do not assume sorted
   * order or that the last element is the 99th percentile). */
  for (i = 0; i < m->num_dist_percentiles; i++) {
    uint8_t pct = m->dist[i].percentage;
    uint32_t val = m->dist[i].percentile;

    if (val > hist_max)
      hist_max = val;

    if (pct == 99u) {
      if (!has_exact_99 || val > hist99) {
        hist99 = val;
        has_exact_99 = true;
      }
    } else if (!has_exact_99 && pct < 99u) {
      if (!has_le99 || pct > best_pct_le99 || (pct == best_pct_le99 && val > hist99)) {
        best_pct_le99 = pct;
        hist99 = val;
        has_le99 = true;
      }
    }
  }

  switch (src) {
    case HDR10PLUS_PEAK_MAXSCL:
      return (double) (maxscl_max ? maxscl_max : hist_max) / 10.0;
    case HDR10PLUS_PEAK_HISTOGRAM:
      return (double) (hist_max ? hist_max : maxscl_max) / 10.0;
    case HDR10PLUS_PEAK_HISTOGRAM99:
      return (double) (hist99 ? hist99 : maxscl_max) / 10.0;
    case HDR10PLUS_PEAK_MAXSCL_LUMA: {
      /* Note: BT.2020-weighting maxscl[0..2] combines independent per-channel
       * peaks that may not come from the same pixel, so highly saturated
       * highlights can under-report peak luminance. */
      if (maxscl_max == 0)
        return (double) hist_max / 10.0;
      double luma = 0.2627 * (double) m->maxscl[0]
          + 0.6780 * (double) m->maxscl[1]
          + 0.0593 * (double) m->maxscl[2];
      return luma / 10.0;
    }
    case HDR10PLUS_PEAK_AUTO:
    default: {
      /* Prefer the 99th-percentile (or max) histogram entry when populated and
       * coherent, clamped to <= maxscl_max when maxscl is present so corrupt
       * histogram outliers cannot inflate max_pq. Fall back to maxscl_max if
       * the histogram is empty or zero. */
      uint32_t candidate = hist99 ? hist99 : hist_max;
      if (candidate > 0) {
        if (maxscl_max > 0 && candidate > maxscl_max)
          candidate = maxscl_max;
        return (double) candidate / 10.0;
      }
      return (double) maxscl_max / 10.0;
    }
  }
}

void
hdr10plus_to_dovi_params (const Hdr10PlusMeta * meta,
    const Hdr10StaticMeta * static_meta, Hdr10PlusPeakSource peak_source,
    bool scene_refresh, DoviP81Params * out)
{
  double avg_nits, max_nits;
  uint16_t min_pq, max_pq, avg_pq;

  memset (out, 0, sizeof *out);

  avg_nits = (double) meta->average_maxrgb / 10.0;
  max_nits = peak_nits_from_meta (meta, peak_source);

  /* Pass 0.1-nit double values directly to hdr10plus_nits_to_pq12 (preserving
   * sub-nit ST 2094-40 precision in dark scenes) and apply CMv2.9 L1 clamping:
   *   min_pq in [0, 12]
   *   max_pq in [2081, 4095]   (2081 ~= 100 nits)
   *   avg_pq in [819, max_pq - 1]
   */
  min_pq = 0;
  max_pq = hdr10plus_nits_to_pq12 (max_nits);
  avg_pq = hdr10plus_nits_to_pq12 (avg_nits);

  if (max_pq < 2081u)
    max_pq = 2081u;
  if (max_pq > 4095u)
    max_pq = 4095u;
  if (avg_pq < 819u)
    avg_pq = 819u;
  if (avg_pq >= max_pq)
    avg_pq = (uint16_t) (max_pq - 1u);

  out->min_pq = min_pq;
  out->max_pq = max_pq;
  out->avg_pq = avg_pq;
  out->scene_refresh = scene_refresh;

  /* Full frame active area (all 0) avoids unintended band dimming on LG OLEDs. */
  out->l5_left = 0;
  out->l5_right = 0;
  out->l5_top = 0;
  out->l5_bottom = 0;

  if (static_meta && static_meta->has_mdcv && static_meta->max_mastering_nits > 0) {
    out->l6_max_dml = static_meta->max_mastering_nits;
    out->l6_min_dml = static_meta->min_mastering_0001 ? static_meta->min_mastering_0001 : 1u;
  } else {
    out->l6_max_dml = 1000u;
    out->l6_min_dml = 1u;
  }

  if (static_meta && static_meta->has_clli) {
    out->l6_max_cll = static_meta->max_cll;
    out->l6_max_fall = static_meta->max_fall;
  } else {
    out->l6_max_cll = 0;
    out->l6_max_fall = 0;
  }
}

/* ------------------------------------------- Dolby Vision Profile 8.1 RPU */

/* MPEG-2 CRC32 (poly 0x04C11DB7, init 0xFFFFFFFF, no final XOR). */
static uint32_t
dovi_crc32 (const uint8_t * data, size_t size)
{
  uint32_t crc = 0xFFFFFFFFu;
  size_t i;
  int b;

  for (i = 0; i < size; i++) {
    crc ^= (uint32_t) data[i] << 24;
    for (b = 0; b < 8; b++)
      crc = (crc << 1) ^ ((crc & 0x80000000u) ? 0x04C11DB7u : 0u);
  }
  return crc;
}

static void
derive_source_pq_from_l6 (uint16_t max_dml, uint16_t min_dml,
    uint16_t * src_min_pq, uint16_t * src_max_pq)
{
  if (*src_min_pq == 0) {
    if (min_dml <= 10u)
      *src_min_pq = 7u;         /* 0.0001..0.001 nits */
    else if (min_dml == 50u)
      *src_min_pq = 62u;        /* 0.005 nits */
    else
      *src_min_pq = hdr10plus_nits_to_pq12 ((double) min_dml / 10000.0);
  }
  if (*src_max_pq == 0) {
    switch (max_dml) {
      case 1000u:  *src_max_pq = 3079u; break;
      case 2000u:  *src_max_pq = 3388u; break;
      case 4000u:  *src_max_pq = 3696u; break;
      case 10000u: *src_max_pq = 4095u; break;
      default:
        *src_max_pq = max_dml ? hdr10plus_nits_to_pq12 ((double) max_dml) : 3079u;
        break;
    }
  }
}

size_t
hdr10plus_encode_dovi_p81_nalu (const DoviP81Params * params,
    uint8_t * out, size_t out_cap)
{
  /* Profile 8.1 BT.2020 limited-range YCbCr -> RGB -> LMS matrices (dovi_tool) */
  static const int16_t ycc_to_rgb[9] = {
    9574, 0, 13802,
    9574, -1540, -5348,
    9574, 17610, 0
  };
  static const uint32_t ycc_offset[3] = {
    16777216u, 134217728u, 134217728u
  };
  static const int16_t rgb_to_lms[9] = {
    7222, 8771, 390,
    2654, 12430, 1300,
    0, 422, 15962
  };
  uint8_t rbsp[192];
  BitWriter w;
  uint16_t src_min_pq, src_max_pq;
  uint16_t l6_max_dml, l6_min_dml;
  size_t rbsp_len, i, pos;
  uint32_t crc;
  int zeros;

  if (!params || !out || out_cap < 16)
    return 0;

  l6_max_dml = params->l6_max_dml ? params->l6_max_dml : 1000u;
  l6_min_dml = params->l6_min_dml ? params->l6_min_dml : 1u;
  if (l6_max_dml > 10000u)
    l6_max_dml = 10000u;
  if (l6_min_dml > 10000u)
    l6_min_dml = 10000u;
  src_min_pq = params->source_min_pq;
  src_max_pq = params->source_max_pq;
  derive_source_pq_from_l6 (l6_max_dml, l6_min_dml, &src_min_pq, &src_max_pq);

  memset (rbsp, 0, sizeof rbsp);
  w.data = rbsp;
  w.cap_bytes = sizeof rbsp;
  w.bit_pos = 0;
  w.overflow = false;

  /* RPU NAL prefix (not covered by CRC32) */
  bw_put (&w, 0x19u, 8);

  /* --- RpuDataHeader (Profile 8.1) --- */
  bw_put (&w, 2u, 6);           /* rpu_type = 2 */
  bw_put (&w, 18u, 11);         /* rpu_format = 18 */
  bw_put (&w, 1u, 4);           /* vdr_rpu_profile = 1 (Profile 8) */
  bw_put (&w, 0u, 4);           /* vdr_rpu_level = 0 */
  bw_put (&w, 1u, 1);           /* vdr_seq_info_present_flag = 1 */
  bw_put (&w, 0u, 1);           /* chroma_resampling_explicit_filter_flag = 0 */
  bw_put (&w, 0u, 2);           /* coefficient_data_type = 0 (fixed point) */
  bw_put_ue (&w, 23u);          /* coefficient_log2_denom = 23 */
  bw_put (&w, 1u, 2);           /* vdr_rpu_normalized_idc = 1 */
  bw_put (&w, 0u, 1);           /* bl_video_full_range_flag = 0 (limited range) */
  bw_put_ue (&w, 2u);           /* bl_bit_depth_minus8 = 2 (10-bit) */
  bw_put_ue (&w, 2u);           /* el_bit_depth_minus8 = 2 (10-bit) */
  bw_put_ue (&w, 4u);           /* vdr_bit_depth_minus8 = 4 (12-bit) */
  bw_put (&w, 0u, 1);           /* spatial_resampling_filter_flag = 0 */
  bw_put (&w, 0u, 3);           /* reserved_zero_3bits = 0 */
  bw_put (&w, 0u, 1);           /* el_spatial_resampling_filter_flag = 0 */
  bw_put (&w, 1u, 1);           /* disable_residual_flag = 1 */
  bw_put (&w, 1u, 1);           /* vdr_dm_metadata_present_flag = 1 */
  bw_put (&w, 0u, 1);           /* use_prev_vdr_rpu_flag = 0 */

  /* --- RpuDataMapping (identity 10-bit polynomial on all 3 components) --- */
  bw_put_ue (&w, 0u);           /* vdr_rpu_id = 0 */
  bw_put_ue (&w, 0u);           /* mapping_color_space = 0 */
  bw_put_ue (&w, 0u);           /* mapping_chroma_format_idc = 0 */
  for (i = 0; i < 3; i++) {
    bw_put_ue (&w, 0u);         /* num_pivots_minus2 = 0 (2 pivots) */
    bw_put (&w, 0u, 10);        /* pivot[0] = 0 */
    bw_put (&w, 1023u, 10);     /* pivot[1] = 1023 */
  }
  bw_put_ue (&w, 0u);           /* num_x_partitions_minus1 = 0 */
  bw_put_ue (&w, 0u);           /* num_y_partitions_minus1 = 0 */
  for (i = 0; i < 3; i++) {
    bw_put_ue (&w, 0u);         /* mapping_idc = 0 (polynomial) */
    bw_put_ue (&w, 0u);         /* poly_order_minus1 = 0 (order 1) */
    bw_put (&w, 0u, 1);         /* linear_interp_flag = 0 */
    bw_put_se (&w, 0);          /* coef[0] int = 0 */
    bw_put (&w, 0u, 23);        /* coef[0] frac = 0 */
    bw_put_se (&w, 1);          /* coef[1] int = 1 */
    bw_put (&w, 0u, 23);        /* coef[1] frac = 0 */
  }

  /* --- VdrDmData (Profile 8.1 PQ BT.2020) --- */
  bw_put_ue (&w, 0u);           /* affected_dm_metadata_id = 0 */
  bw_put_ue (&w, 0u);           /* current_dm_metadata_id = 0 */
  bw_put_ue (&w, params->scene_refresh ? 1u : 0u); /* scene_refresh_flag */
  for (i = 0; i < 9; i++)
    bw_put (&w, (uint16_t) ycc_to_rgb[i], 16);
  for (i = 0; i < 3; i++)
    bw_put (&w, ycc_offset[i], 32);
  for (i = 0; i < 9; i++)
    bw_put (&w, (uint16_t) rgb_to_lms[i], 16);
  bw_put (&w, 65535u, 16);      /* signal_eotf = 65535 (PQ) */
  bw_put (&w, 0u, 16);          /* signal_eotf_param0 */
  bw_put (&w, 0u, 16);          /* signal_eotf_param1 */
  bw_put (&w, 0u, 32);          /* signal_eotf_param2 */
  bw_put (&w, 12u, 5);          /* signal_bit_depth = 12 */
  bw_put (&w, 0u, 2);           /* signal_color_space = 0 (YCbCr) */
  bw_put (&w, 0u, 2);           /* signal_chroma_format = 0 (4:2:0) */
  bw_put (&w, 1u, 2);           /* signal_full_range_flag = 1 */
  bw_put (&w, src_min_pq & 0x0FFFu, 12);
  bw_put (&w, src_max_pq & 0x0FFFu, 12);
  bw_put (&w, 42u, 10);         /* source_diagonal = 42 */

  /* --- CMv2.9 Extension Metadata Blocks (L1, L5, L6) --- */
  bw_put_ue (&w, 3u);           /* num_ext_blocks = 3 */
  bw_align (&w);                /* dm_alignment_zero_bit */

  /* Level 1 (5 bytes = 40 bits: 3x12b + 4b pad) */
  bw_put_ue (&w, 5u);
  bw_put (&w, 1u, 8);
  bw_put (&w, params->min_pq & 0x0FFFu, 12);
  bw_put (&w, params->max_pq & 0x0FFFu, 12);
  bw_put (&w, params->avg_pq & 0x0FFFu, 12);
  bw_put (&w, 0u, 4);

  /* Level 5 (7 bytes = 56 bits: 4x13b + 4b pad) */
  bw_put_ue (&w, 7u);
  bw_put (&w, 5u, 8);
  bw_put (&w, params->l5_left & 0x1FFFu, 13);
  bw_put (&w, params->l5_right & 0x1FFFu, 13);
  bw_put (&w, params->l5_top & 0x1FFFu, 13);
  bw_put (&w, params->l5_bottom & 0x1FFFu, 13);
  bw_put (&w, 0u, 4);

  /* Level 6 (8 bytes = 64 bits: 4x16b, each <= 10000 per ETSI GS CCM 001) */
  bw_put_ue (&w, 8u);
  bw_put (&w, 6u, 8);
  bw_put (&w, l6_max_dml, 16);
  bw_put (&w, l6_min_dml, 16);
  bw_put (&w, params->l6_max_cll > 10000u ? 10000u : params->l6_max_cll, 16);
  bw_put (&w, params->l6_max_fall > 10000u ? 10000u : params->l6_max_fall, 16);

  bw_align (&w);
  if (w.overflow)
    return 0;

  rbsp_len = w.bit_pos / 8u;
  crc = dovi_crc32 (rbsp + 1, rbsp_len - 1);
  bw_put (&w, crc, 32);
  bw_put (&w, 0x80u, 8);
  if (w.overflow)
    return 0;
  rbsp_len = w.bit_pos / 8u;

  /* Emit NAL header (0x7C 0x01 = HEVC UNSPEC62) + Annex-B escaped RBSP.
   * Both header bytes (0x7C, 0x01) are non-zero, so the trailing-zero run
   * crossing the NAL header -> RBSP boundary is strictly 0 (and rbsp[0] is 0x19). */
  pos = 0;
  out[pos++] = 0x7Cu;
  out[pos++] = 0x01u;
  zeros = 0;
  for (i = 0; i < rbsp_len; i++) {
    uint8_t b = rbsp[i];
    if (zeros >= 2 && b <= 0x03u) {
      if (pos >= out_cap)
        return 0;
      out[pos++] = 0x03u;
      zeros = 0;
    }
    if (pos >= out_cap)
      return 0;
    out[pos++] = b;
    zeros = (b == 0x00u) ? (zeros + 1) : 0;
  }
  return pos;
}

static bool
ascii_streq_ci (const char * a, const char * b)
{
  while (*a && *b) {
    unsigned char ca = (unsigned char) *a++;
    unsigned char cb = (unsigned char) *b++;
    if (ca >= 'A' && ca <= 'Z')
      ca = (unsigned char) (ca + ('a' - 'A'));
    if (cb >= 'A' && cb <= 'Z')
      cb = (unsigned char) (cb + ('a' - 'A'));
    if (ca != cb)
      return false;
  }
  return *a == '\0' && *b == '\0';
}

Hdr10PlusPeakSource
hdr10plus_peak_source_from_str (const char * s)
{
  if (!s || !*s)
    return HDR10PLUS_PEAK_AUTO;
  if (ascii_streq_ci (s, "auto"))
    return HDR10PLUS_PEAK_AUTO;
  if (ascii_streq_ci (s, "maxscl"))
    return HDR10PLUS_PEAK_MAXSCL;
  if (ascii_streq_ci (s, "histogram"))
    return HDR10PLUS_PEAK_HISTOGRAM;
  if (ascii_streq_ci (s, "histogram99") || ascii_streq_ci (s, "hist99"))
    return HDR10PLUS_PEAK_HISTOGRAM99;
  if (ascii_streq_ci (s, "luma") || ascii_streq_ci (s, "maxscl-luma"))
    return HDR10PLUS_PEAK_MAXSCL_LUMA;
  return HDR10PLUS_PEAK_AUTO;
}

const char *
hdr10plus_peak_source_name (Hdr10PlusPeakSource src)
{
  switch (src) {
    case HDR10PLUS_PEAK_MAXSCL:      return "maxscl";
    case HDR10PLUS_PEAK_HISTOGRAM:   return "histogram";
    case HDR10PLUS_PEAK_HISTOGRAM99: return "histogram99";
    case HDR10PLUS_PEAK_MAXSCL_LUMA: return "luma";
    case HDR10PLUS_PEAK_AUTO:
    default:                         return "auto";
  }
}
