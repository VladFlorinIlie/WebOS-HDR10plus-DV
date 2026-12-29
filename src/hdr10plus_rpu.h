/* SPDX-License-Identifier: LGPL-2.1-or-later
 * hdr10plus_rpu.h -- Pure C11 SMPTE ST 2094-40 (HDR10+) SEI parser and
 * Dolby Vision Profile 8.1 RPU (NAL_UNSPEC62) generator.
 *
 * Parses HEVC PREFIX_SEI (NAL type 39):
 *   - payload type 4:   ITU-T T.35 SMPTE ST 2094-40 (HDR10+ dynamic metadata)
 *   - payload type 137: Mastering Display Colour Volume (MDCV / ST 2086)
 *   - payload type 144: Content Light Level Info (CLLI / MaxCLL & MaxFALL)
 *
 * Generates spec-compliant Dolby Vision Profile 8.1 RPU (ETSI GS CCM 001,
 * CMv2.9 with L1 + L5 + L6, identity 10-bit polynomial reshaping, MPEG-2 CRC32,
 * and Annex-B emulation prevention bytes).
 */
#ifndef HDR10PLUS_RPU_H
#define HDR10PLUS_RPU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HDR10PLUS_MAX_DIST_PERCENTILES 15
#define HDR10PLUS_MAX_RPU_BYTES        256

typedef enum {
  HDR10PLUS_PEAK_AUTO = 0,          /* Valid 99%/max histogram clamped to MaxSCL when present */
  HDR10PLUS_PEAK_MAXSCL = 1,        /* Max of maxscl[0..2] */
  HDR10PLUS_PEAK_HISTOGRAM = 2,     /* Max percentile in distribution_maxrgb */
  HDR10PLUS_PEAK_HISTOGRAM99 = 3,   /* Explicit 99% entry (or highest <= 99%) in distribution_maxrgb */
  HDR10PLUS_PEAK_MAXSCL_LUMA = 4    /* BT.2020 luminance weighted from maxscl[R,G,B] */
} Hdr10PlusPeakSource;

typedef struct {
  uint8_t  percentage;
  uint32_t percentile;              /* 0.1 cd/m^2 units (0..100000) */
} Hdr10PlusDistEntry;

typedef struct {
  uint8_t  country_code;            /* 0xB5 */
  uint16_t provider_code;           /* 0x003C */
  uint16_t provider_oriented_code;  /* 0x0001 (or 0x0003) */
  uint8_t  application_identifier;  /* 4 */
  uint8_t  application_version;     /* 0 or 1 */
  uint8_t  num_windows;             /* 1..3 */

  uint32_t target_max_luminance;    /* cd/m^2 (0..10000) */
  uint32_t maxscl[3];               /* 0.1 cd/m^2 units (0..100000) */
  uint32_t average_maxrgb;          /* 0.1 cd/m^2 units (0..100000) */
  uint8_t  num_dist_percentiles;
  Hdr10PlusDistEntry dist[HDR10PLUS_MAX_DIST_PERCENTILES];
  uint16_t fraction_bright_pixels;
  bool     tone_mapping_flag;
} Hdr10PlusMeta;

typedef struct {
  bool     has_mdcv;
  uint16_t max_mastering_nits;      /* cd/m^2, e.g. 1000 or 4000 */
  uint16_t min_mastering_0001;      /* 0.0001 cd/m^2 units, e.g. 1 or 50 */

  bool     has_clli;
  uint16_t max_cll;                 /* cd/m^2 */
  uint16_t max_fall;                /* cd/m^2 */
} Hdr10StaticMeta;

typedef struct {
  uint16_t min_pq;                  /* 12-bit PQ (0..4095) */
  uint16_t max_pq;                  /* 12-bit PQ (0..4095) */
  uint16_t avg_pq;                  /* 12-bit PQ (0..4095) */
  bool     scene_refresh;

  uint16_t l5_left;
  uint16_t l5_right;
  uint16_t l5_top;
  uint16_t l5_bottom;

  uint16_t l6_max_dml;              /* cd/m^2, default 1000 */
  uint16_t l6_min_dml;              /* 0.0001 cd/m^2, default 1 */
  uint16_t l6_max_cll;              /* cd/m^2 */
  uint16_t l6_max_fall;             /* cd/m^2 */

  uint16_t source_min_pq;           /* 0 => derive from l6 */
  uint16_t source_max_pq;           /* 0 => derive from l6 */
} DoviP81Params;

/* Convert cd/m^2 (nits, 0..10000) to 12-bit ST 2084 PQ code (0..4095). */
uint16_t hdr10plus_nits_to_pq12 (double nits);

/* Parse a raw T.35 payload (already unescaped RBSP bytes starting at country_code 0xB5).
 * Returns true if valid SMPTE ST 2094-40 HDR10+ metadata was parsed. */
bool hdr10plus_parse_t35 (const uint8_t * data, size_t size, Hdr10PlusMeta * out);

/* Inspect an HEVC PREFIX_SEI NAL unit (starting at the 2-byte NAL header,
 * i.e. ((nal[0] >> 1) & 0x3f) == 39, with Annex-B emulation prevention still present).
 * Extracts HDR10+ metadata (if present) and/or updates static MDCV/CLLI metadata.
 * Returns true if an HDR10+ ST 2094-40 SEI message was found and parsed. */
bool hdr10plus_parse_sei_nalu (const uint8_t * nalu, size_t nalu_size,
    Hdr10PlusMeta * hdr10plus_out, Hdr10StaticMeta * static_io);

/* Compute clamped Dolby Vision CMv2.9 L1 parameters from parsed HDR10+ metadata. */
void hdr10plus_to_dovi_params (const Hdr10PlusMeta * meta,
    const Hdr10StaticMeta * static_meta, Hdr10PlusPeakSource peak_source,
    bool scene_refresh, DoviP81Params * out);

/* Encode a complete Dolby Vision Profile 8.1 HEVC UNSPEC62 NAL unit:
 *   [0x7C, 0x01, <emulation-prevention-escaped RPU payload starting with 0x19>]
 * Does NOT include Annex-B start code or length prefix.
 * Returns written byte length (> 0) on success, or 0 if out_cap is too small. */
size_t hdr10plus_encode_dovi_p81_nalu (const DoviP81Params * params,
    uint8_t * out, size_t out_cap);

/* Parse a peak source name ("auto", "maxscl", "histogram", "histogram99", "luma"). */
Hdr10PlusPeakSource hdr10plus_peak_source_from_str (const char * s);
const char * hdr10plus_peak_source_name (Hdr10PlusPeakSource src);

#ifdef __cplusplus
}
#endif

#endif /* HDR10PLUS_RPU_H */
