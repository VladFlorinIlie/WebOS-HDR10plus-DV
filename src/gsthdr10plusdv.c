/* SPDX-License-Identifier: LGPL-2.1-or-later
 * gsthdr10plusdv.c -- On-the-fly HDR10+ (ST 2094-40) -> Dolby Vision Profile 8.1
 * GStreamer parser wrapper plugin for rooted LG webOS 25/26 TVs.
 *
 * Architecture:
 *   hdr10plusparse (GstBin, rank GST_RANK_SECONDARY + 6 = 134):
 *     wraps LG's h265parse (rank 128) -> hdr10plusconv (GstElement).
 *
 *   Coexistence with dts_restore_plus:
 *     - dovifelparse is ranked GST_RANK_SECONDARY + 12 (140) with caps
 *       `video/x-h265, dolby-vision=true, dolby-vision-profile=7`, so DV P7 FEL
 *       still binds dovifelparse first without ever entering hdr10plusparse.
 *     - Existing Dolby Vision streams (P5, P8, P7 without FEL) pass through our
 *       inner h265parse (preserving dts_restore_plus's P7/L5 normalization) and
 *       bypass hdr10plusconv with zero copies.
 *     - Plain SDR / static HDR10 / HLG streams exit probing after at most
 *       HDR10PLUS_PROBE_MAX frames and switch to zero-copy passthrough.
 *     - HEVC streams carrying SMPTE ST 2094-40 HDR10+ SEI (and no existing DV
 *       NAL 62 RPU) have their downstream caps upgraded to
 *       `dolby-vision=(boolean)true, dolby-vision-profile=(int)8` and receive a
 *       per-frame Profile 8.1 RPU NAL unit (UNSPEC62) appended as a shallow
 *       GstMemory block (no frame payload memcpy).
 *
 *   Links only GStreamer core + GLib + libm (zero gst-plugins-bad or FFmpeg
 *   dependencies), targeting ARM EABI5 soft-float (0x5000200), GLIBC <= 2.35.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <gst/gst.h>

#include "hdr10plus_rpu.h"

GST_DEBUG_CATEGORY_STATIC (hdr10plusdv_debug);
#define GST_CAT_DEFAULT (hdr10plusdv_debug)

#ifndef HDR10PLUS_LOG_PATH
#define HDR10PLUS_LOG_PATH "/run/hdr10plusdv/plugin.log"
#endif

#ifndef HDR10PLUS_DISABLED_FLAG
#define HDR10PLUS_DISABLED_FLAG "/var/lib/webosbrew/hdr10plusdv/paused"
#endif

#ifndef HDR10PLUS_PEAK_FILE
#define HDR10PLUS_PEAK_FILE "/var/lib/webosbrew/hdr10plusdv/peak-source"
#endif

/* Maximum frames held before deciding that a non-DV Main 10 HEVC stream has no
 * HDR10+ SEI and falling back to zero-copy passthrough. */
#define HDR10PLUS_PROBE_MAX 8u

#define HDR10PLUS_LOG_MAX_BYTES (128u * 1024u)

static GMutex conv_log_mutex;

static void G_GNUC_PRINTF (1, 2)
conv_note (const gchar * format, ...)
{
  FILE *fp;
  GDateTime *now;
  gchar *when;
  va_list args;
  long size;

  g_mutex_lock (&conv_log_mutex);
  fp = fopen (HDR10PLUS_LOG_PATH, "a");
  if (!fp) {
    g_mutex_unlock (&conv_log_mutex);
    return;
  }
  fseek (fp, 0, SEEK_END);
  size = ftell (fp);
  if (size > (long) HDR10PLUS_LOG_MAX_BYTES) {
    fclose (fp);
    fp = fopen (HDR10PLUS_LOG_PATH, "w");
    if (!fp) {
      g_mutex_unlock (&conv_log_mutex);
      return;
    }
  }
  now = g_date_time_new_now_local ();
  when = g_date_time_format (now, "%F %T");
  fprintf (fp, "%s ", when);
  va_start (args, format);
  vfprintf (fp, format, args);
  va_end (args);
  fputc ('\n', fp);
  g_free (when);
  g_date_time_unref (now);
  fclose (fp);
  g_mutex_unlock (&conv_log_mutex);
}

static gboolean
conv_is_paused (void)
{
  return g_file_test (HDR10PLUS_DISABLED_FLAG, G_FILE_TEST_EXISTS);
}

static Hdr10PlusPeakSource
conv_read_peak_source (void)
{
  gchar *contents = NULL;
  Hdr10PlusPeakSource src = HDR10PLUS_PEAK_AUTO;

  if (g_file_get_contents (HDR10PLUS_PEAK_FILE, &contents, NULL, NULL) && contents) {
    g_strstrip (contents);
    src = hdr10plus_peak_source_from_str (contents);
    g_free (contents);
  }
  return src;
}

/* ----------------------------------------------------- HEVC AU NAL scanner */

typedef struct {
  gboolean found_hdr10plus;
  gboolean has_existing_rpu;
  gboolean is_random_access;
  Hdr10PlusMeta meta;
} AuScanResult;

static void
scan_nalu (const guint8 * nalu, gsize nalu_size,
    Hdr10StaticMeta * static_meta, AuScanResult * res)
{
  guint8 nal_type;

  if (nalu_size < 2)
    return;
  nal_type = (nalu[0] >> 1) & 0x3Fu;
  if (nal_type == 62u) {
    res->has_existing_rpu = TRUE;
  } else if (nal_type == 19u || nal_type == 20u || nal_type == 21u) {
    /* IDR_W_RADL, IDR_N_LP, CRA_NUT */
    res->is_random_access = TRUE;
  } else if (nal_type == 39u) {
    /* PREFIX_SEI_NUT */
    Hdr10PlusMeta parsed;
    if (hdr10plus_parse_sei_nalu (nalu, nalu_size, &parsed, static_meta)) {
      res->found_hdr10plus = TRUE;
      res->meta = parsed;
    }
  }
}

static gsize
find_annexb_start (const guint8 * data, gsize size, gsize from, gsize * sc_len)
{
  gsize i;

  for (i = from; i + 3 <= size; i++) {
    if (data[i] == 0x00u && data[i + 1] == 0x00u) {
      if (data[i + 2] == 0x01u) {
        *sc_len = 3;
        return i;
      }
      if (i + 4 <= size && data[i + 2] == 0x00u && data[i + 3] == 0x01u) {
        *sc_len = 4;
        return i;
      }
    }
  }
  *sc_len = 0;
  return size;
}

static void
scan_access_unit (const guint8 * data, gsize size, guint length_size,
    Hdr10StaticMeta * static_meta, AuScanResult * res)
{
  memset (res, 0, sizeof *res);
  if (!data || size < 3)
    return;

  if (length_size == 0) {
    /* Annex-B byte-stream */
    gsize sc_len = 0;
    gsize pos = find_annexb_start (data, size, 0, &sc_len);

    while (pos < size && sc_len > 0) {
      gsize nal_start = pos + sc_len;
      gsize next_sc_len = 0;
      gsize next_pos = find_annexb_start (data, size, nal_start, &next_sc_len);

      if (next_pos > nal_start)
        scan_nalu (data + nal_start, next_pos - nal_start, static_meta, res);
      pos = next_pos;
      sc_len = next_sc_len;
    }
  } else {
    /* Length-prefixed hvc1 / hev1 */
    gsize pos = 0;

    while (pos + length_size <= size) {
      gsize nal_len = 0;
      guint k;

      for (k = 0; k < length_size; k++)
        nal_len = (nal_len << 8) | data[pos + k];
      pos += length_size;
      if (nal_len == 0 || nal_len > size - pos)
        break;
      scan_nalu (data + pos, nal_len, static_meta, res);
      pos += nal_len;
    }
  }
}

/* --------------------------------------------------------- hdr10plusconv */

typedef enum {
  CONV_PROBE = 0,               /* holding frames until HDR10+ is confirmed or ruled out */
  CONV_ACTIVE,                  /* HDR10+ detected: injecting DV Profile 8.1 RPU */
  CONV_PLAIN                    /* passthrough (zero-copy) */
} ConvMode;

typedef struct {
  GstElement parent;
  GstPad *sink;
  GstPad *src;

  ConvMode mode;
  GstCaps *caps;
  gboolean caps_sent;
  guint length_size;            /* 0 = Annex-B byte-stream, 1..4 = hvc1/hev1 */
  Hdr10PlusPeakSource peak_source;

  GQueue held;                  /* queued GstBuffer* and GstEvent* during CONV_PROBE */
  guint held_buffers;

  Hdr10StaticMeta static_meta;
  gboolean has_rpu;
  guint8 rpu_nalu[HDR10PLUS_MAX_RPU_BYTES];
  gsize rpu_nalu_len;
  uint16_t last_min_pq;
  uint16_t last_max_pq;
  uint16_t last_avg_pq;
  gboolean force_scene_refresh;
  gboolean rpu_has_scene_refresh;
  guint64 frames_converted;
} Hdr10PlusConv;

typedef struct {
  GstElementClass parent;
} Hdr10PlusConvClass;

static GType hdr10plus_conv_get_type (void);
G_DEFINE_TYPE (Hdr10PlusConv, hdr10plus_conv, GST_TYPE_ELEMENT)
#define HDR10PLUS_CONV(obj) ((Hdr10PlusConv *) (obj))

static GstStaticPadTemplate conv_sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS ("video/x-h265"));

static GstStaticPadTemplate conv_src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS ("video/x-h265, parsed = (boolean) true"));

static void
conv_drop_held (Hdr10PlusConv * self)
{
  GstMiniObject *item;

  while ((item = g_queue_pop_head (&self->held)) != NULL)
    gst_mini_object_unref (item);
  self->held_buffers = 0;
}

static void
conv_reset (Hdr10PlusConv * self)
{
  conv_drop_held (self);
  gst_clear_caps (&self->caps);
  self->caps_sent = FALSE;
  self->mode = CONV_PROBE;
  self->length_size = 0;
  memset (&self->static_meta, 0, sizeof self->static_meta);
  self->has_rpu = FALSE;
  self->rpu_nalu_len = 0;
  self->last_min_pq = 0;
  self->last_max_pq = 0;
  self->last_avg_pq = 0;
  self->force_scene_refresh = TRUE;
  self->rpu_has_scene_refresh = FALSE;
  self->frames_converted = 0;
}

static void
conv_read_caps (Hdr10PlusConv * self)
{
  const GstStructure *s = gst_caps_get_structure (self->caps, 0);
  const gchar *fmt = gst_structure_get_string (s, "stream-format");

  self->length_size = 0;
  if (fmt && (!strcmp (fmt, "hvc1") || !strcmp (fmt, "hev1"))) {
    const GValue *cdv = gst_structure_get_value (s, "codec_data");
    GstBuffer *cd = cdv ? gst_value_get_buffer (cdv) : NULL;
    guint8 b = 3;

    if (cd && gst_buffer_get_size (cd) >= 22)
      gst_buffer_extract (cd, 21, &b, 1);
    self->length_size = (b & 3u) + 1u;
  }
}

static gboolean
conv_caps_can_be_hdr10plus (const GstCaps * caps)
{
  const GstStructure *s = gst_caps_get_structure (caps, 0);
  gboolean dovi = FALSE;
  const gchar *profile;

  if (!s)
    return FALSE;
  /* Already Dolby Vision: never interfere. */
  if (gst_structure_get_boolean (s, "dolby-vision", &dovi) && dovi)
    return FALSE;
  /* 8-bit HEVC cannot be HDR10+ (always 10-bit PQ). */
  profile = gst_structure_get_string (s, "profile");
  if (profile && strcmp (profile, "main") == 0)
    return FALSE;
  return TRUE;
}

static void
conv_send_caps (Hdr10PlusConv * self)
{
  GstCaps *out_caps = gst_caps_copy (self->caps);

  if (self->mode == CONV_ACTIVE) {
    GstStructure *s = gst_caps_get_structure (out_caps, 0);
    gst_structure_set (s,
        "dolby-vision", G_TYPE_BOOLEAN, TRUE,
        "dolby-vision-profile", G_TYPE_INT, 8,
        NULL);
  }
  gst_pad_push_event (self->src, gst_event_new_caps (out_caps));
  gst_caps_unref (out_caps);
  self->caps_sent = TRUE;
}

static gboolean
conv_encode_cached_rpu (Hdr10PlusConv * self, gboolean scene_refresh)
{
  DoviP81Params params;
  size_t len;

  memset (&params, 0, sizeof params);
  params.min_pq = self->last_min_pq;
  params.max_pq = self->last_max_pq;
  params.avg_pq = self->last_avg_pq;
  params.scene_refresh = scene_refresh;
  params.l6_max_dml = self->static_meta.has_mdcv ? self->static_meta.max_mastering_nits : 1000u;
  params.l6_min_dml = self->static_meta.has_mdcv && self->static_meta.min_mastering_0001
      ? self->static_meta.min_mastering_0001 : 1u;
  params.l6_max_cll = self->static_meta.has_clli ? self->static_meta.max_cll : 0u;
  params.l6_max_fall = self->static_meta.has_clli ? self->static_meta.max_fall : 0u;
  len = hdr10plus_encode_dovi_p81_nalu (&params, self->rpu_nalu, sizeof self->rpu_nalu);
  if (len == 0)
    return FALSE;
  self->rpu_nalu_len = len;
  self->rpu_has_scene_refresh = scene_refresh;
  if (scene_refresh)
    self->force_scene_refresh = FALSE;
  return TRUE;
}

static gboolean
conv_update_rpu (Hdr10PlusConv * self, const Hdr10PlusMeta * meta, gboolean is_key)
{
  DoviP81Params params;
  gboolean scene_cut;
  size_t len;

  hdr10plus_to_dovi_params (meta, &self->static_meta, self->peak_source, FALSE, &params);
  scene_cut = self->force_scene_refresh || is_key || !self->has_rpu
      || params.min_pq != self->last_min_pq
      || params.max_pq != self->last_max_pq
      || params.avg_pq != self->last_avg_pq;
  params.scene_refresh = scene_cut;

  len = hdr10plus_encode_dovi_p81_nalu (&params, self->rpu_nalu, sizeof self->rpu_nalu);
  if (len == 0)
    return FALSE;

  self->rpu_nalu_len = len;
  self->has_rpu = TRUE;
  self->last_min_pq = params.min_pq;
  self->last_max_pq = params.max_pq;
  self->last_avg_pq = params.avg_pq;
  self->force_scene_refresh = FALSE;
  self->rpu_has_scene_refresh = scene_cut;
  return TRUE;
}

static GstBuffer *
conv_append_rpu (Hdr10PlusConv * self, GstBuffer * buffer)
{
  gsize prefix_len = (self->length_size == 0) ? 4u : self->length_size;
  gsize total = prefix_len + self->rpu_nalu_len;
  guint8 *block;
  GstMemory *mem;
  GstBuffer *out;

  if (!self->has_rpu || self->rpu_nalu_len == 0)
    return buffer;
  if (self->length_size > 0 && self->length_size < 4u
      && self->rpu_nalu_len >= ((gsize) 1u << (self->length_size * 8u)))
    return buffer;

  block = g_malloc (total);
  if (self->length_size == 0) {
    block[0] = 0x00u;
    block[1] = 0x00u;
    block[2] = 0x00u;
    block[3] = 0x01u;
  } else {
    gsize v = self->rpu_nalu_len;
    guint k;
    for (k = self->length_size; k > 0; k--) {
      block[k - 1] = (guint8) (v & 0xFFu);
      v >>= 8;
    }
  }
  memcpy (block + prefix_len, self->rpu_nalu, self->rpu_nalu_len);

  /* Shallow-copy the buffer if shared so we never memcpy the 4K HEVC frame. */
  out = gst_buffer_make_writable (buffer);
  mem = gst_memory_new_wrapped (GST_MEMORY_FLAG_READONLY, block, total, 0, total, block, g_free);
  gst_buffer_append_memory (out, mem);
  return out;
}

static GstFlowReturn
conv_push_active (Hdr10PlusConv * self, GstBuffer * buffer)
{
  GstMapInfo map;
  AuScanResult scan;

  memset (&scan, 0, sizeof scan);
  if (gst_buffer_map (buffer, &map, GST_MAP_READ)) {
    scan_access_unit (map.data, map.size, self->length_size, &self->static_meta, &scan);
    gst_buffer_unmap (buffer, &map);
  }

  /* If a buffer unexpectedly carries its own DV RPU, don't duplicate it. */
  if (scan.has_existing_rpu)
    return gst_pad_push (self->src, buffer);

  if (scan.found_hdr10plus) {
    conv_update_rpu (self, &scan.meta, scan.is_random_access);
  } else if (self->has_rpu) {
    gboolean want_refresh = scan.is_random_access || self->force_scene_refresh;
    if (want_refresh != self->rpu_has_scene_refresh)
      conv_encode_cached_rpu (self, want_refresh);
  }

  buffer = conv_append_rpu (self, buffer);
  self->frames_converted++;
  return gst_pad_push (self->src, buffer);
}

static GstFlowReturn
conv_decide (Hdr10PlusConv * self, ConvMode mode, const gchar * reason)
{
  GstFlowReturn ret = GST_FLOW_OK;
  GstMiniObject *item;

  self->mode = mode;
  if (mode == CONV_ACTIVE) {
    conv_note ("HDR10+ -> DV P8.1 active (%s, peak=%s, L1=[%u,%u,%u], L6=[%u,%u,%u,%u])",
        self->length_size ? "hvc1/hev1" : "byte-stream",
        hdr10plus_peak_source_name (self->peak_source),
        self->last_min_pq, self->last_max_pq, self->last_avg_pq,
        self->static_meta.has_mdcv ? self->static_meta.max_mastering_nits : 1000u,
        self->static_meta.has_mdcv ? self->static_meta.min_mastering_0001 : 1u,
        self->static_meta.has_clli ? self->static_meta.max_cll : 0u,
        self->static_meta.has_clli ? self->static_meta.max_fall : 0u);
  } else if (reason) {
    conv_note ("passthrough: %s", reason);
  }

  if (!self->caps_sent && self->caps != NULL)
    conv_send_caps (self);

  while ((item = g_queue_pop_head (&self->held)) != NULL) {
    if (GST_IS_EVENT (item)) {
      gst_pad_push_event (self->src, GST_EVENT_CAST (item));
    } else if (ret == GST_FLOW_OK) {
      GstBuffer *buf = GST_BUFFER_CAST (item);
      if (mode == CONV_ACTIVE)
        ret = conv_push_active (self, buf);
      else
        ret = gst_pad_push (self->src, buf);
    } else {
      gst_mini_object_unref (item);
    }
  }
  self->held_buffers = 0;
  return ret;
}

static GstFlowReturn
conv_chain (GstPad * pad, GstObject * parent, GstBuffer * buffer)
{
  Hdr10PlusConv *self = HDR10PLUS_CONV (parent);
  GstMapInfo map;
  AuScanResult scan;

  (void) pad;

  if (self->mode == CONV_PLAIN)
    return gst_pad_push (self->src, buffer);
  if (self->mode == CONV_ACTIVE)
    return conv_push_active (self, buffer);

  /* CONV_PROBE */
  if (self->caps == NULL) {
    gst_buffer_unref (buffer);
    return GST_FLOW_NOT_NEGOTIATED;
  }

  memset (&scan, 0, sizeof scan);
  if (gst_buffer_map (buffer, &map, GST_MAP_READ)) {
    scan_access_unit (map.data, map.size, self->length_size, &self->static_meta, &scan);
    gst_buffer_unmap (buffer, &map);
  }

  g_queue_push_tail (&self->held, buffer);
  self->held_buffers++;

  if (scan.has_existing_rpu)
    return conv_decide (self, CONV_PLAIN, "stream already carries DV RPU");

  if (scan.found_hdr10plus) {
    if (conv_update_rpu (self, &scan.meta, TRUE)) {
      self->force_scene_refresh = TRUE;
      return conv_decide (self, CONV_ACTIVE, NULL);
    }
    return conv_decide (self, CONV_PLAIN, "RPU encoding failed");
  }

  if (self->held_buffers >= HDR10PLUS_PROBE_MAX)
    return conv_decide (self, CONV_PLAIN, "no HDR10+ SEI in first frames");

  return GST_FLOW_OK;
}

static gboolean
conv_sink_query (GstPad * pad, GstObject * parent, GstQuery * query)
{
  Hdr10PlusConv *self = HDR10PLUS_CONV (parent);

  if (GST_QUERY_TYPE (query) == GST_QUERY_CAPS) {
    GstCaps *filter = NULL, *peer, *res;

    gst_query_parse_caps (query, &filter);
    peer = gst_pad_peer_query_caps (self->src, NULL);
    if (peer) {
      GstCaps *tmpl = gst_pad_get_pad_template_caps (pad);
      GstCaps *clean = gst_caps_make_writable (peer);
      GstCaps *allowed;
      guint i;

      for (i = 0; i < gst_caps_get_size (clean); i++) {
        GstStructure *st = gst_caps_get_structure (clean, i);
        gst_structure_remove_fields (st, "dolby-vision", "dolby-vision-profile", NULL);
      }
      allowed = gst_caps_intersect_full (clean, tmpl, GST_CAPS_INTERSECT_FIRST);
      gst_caps_unref (clean);
      gst_caps_unref (tmpl);
      if (filter) {
        res = gst_caps_intersect_full (filter, allowed, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref (allowed);
      } else {
        res = allowed;
      }
      gst_query_set_caps_result (query, res);
      gst_caps_unref (res);
      return TRUE;
    }
  }
  return gst_pad_query_default (pad, parent, query);
}

static gboolean
conv_event (GstPad * pad, GstObject * parent, GstEvent * event)
{
  Hdr10PlusConv *self = HDR10PLUS_CONV (parent);

  switch (GST_EVENT_TYPE (event)) {
    case GST_EVENT_STREAM_START:
      conv_reset (self);
      break;
    case GST_EVENT_CAPS: {
      GstCaps *caps = NULL;
      gboolean first = (self->caps == NULL);

      gst_event_parse_caps (event, &caps);
      gst_caps_replace (&self->caps, caps);
      conv_read_caps (self);
      gst_event_unref (event);

      if (first) {
        self->peak_source = conv_read_peak_source ();
        if (conv_is_paused ()) {
          self->mode = CONV_PLAIN;
          conv_send_caps (self);
        } else if (!conv_caps_can_be_hdr10plus (caps)) {
          self->mode = CONV_PLAIN;
          conv_send_caps (self);
        } else {
          self->mode = CONV_PROBE;
        }
      } else if (self->mode != CONV_PROBE) {
        /* Guard mid-stream caps renegotiation: if upstream switched to SDR or
         * native Dolby Vision without STREAM_START, fall back to passthrough. */
        if (self->mode == CONV_ACTIVE && !conv_caps_can_be_hdr10plus (caps)) {
          self->mode = CONV_PLAIN;
          self->has_rpu = FALSE;
          self->rpu_nalu_len = 0;
        } else if (self->mode == CONV_ACTIVE) {
          self->force_scene_refresh = TRUE;
        }
        conv_send_caps (self);
      }
      return TRUE;
    }
    case GST_EVENT_FLUSH_STOP:
      conv_drop_held (self);
      self->force_scene_refresh = TRUE;
      break;
    case GST_EVENT_EOS:
      if (self->mode == CONV_PROBE)
        conv_decide (self, CONV_PLAIN, "EOS before HDR10+ SEI");
      break;
    default:
      break;
  }

  if (self->mode == CONV_PROBE && GST_EVENT_IS_SERIALIZED (event)
      && GST_EVENT_TYPE (event) != GST_EVENT_STREAM_START
      && GST_EVENT_TYPE (event) != GST_EVENT_FLUSH_STOP
      && GST_EVENT_TYPE (event) != GST_EVENT_EOS) {
    g_queue_push_tail (&self->held, event);
    return TRUE;
  }

  return gst_pad_event_default (pad, parent, event);
}

static GstStateChangeReturn
conv_change_state (GstElement * element, GstStateChange transition)
{
  Hdr10PlusConv *self = HDR10PLUS_CONV (element);
  GstStateChangeReturn ret;

  if (transition == GST_STATE_CHANGE_READY_TO_PAUSED)
    conv_reset (self);
  ret = GST_ELEMENT_CLASS (hdr10plus_conv_parent_class)->change_state (element, transition);
  if (transition == GST_STATE_CHANGE_PAUSED_TO_READY
      || (transition == GST_STATE_CHANGE_READY_TO_PAUSED && ret == GST_STATE_CHANGE_FAILURE))
    conv_reset (self);
  return ret;
}

static void
conv_finalize (GObject * object)
{
  Hdr10PlusConv *self = HDR10PLUS_CONV (object);

  conv_reset (self);
  G_OBJECT_CLASS (hdr10plus_conv_parent_class)->finalize (object);
}

static void
hdr10plus_conv_init (Hdr10PlusConv * self)
{
  g_queue_init (&self->held);
  self->sink = gst_pad_new_from_static_template (&conv_sink_template, "sink");
  self->src = gst_pad_new_from_static_template (&conv_src_template, "src");
  gst_pad_set_chain_function (self->sink, conv_chain);
  gst_pad_set_event_function (self->sink, conv_event);
  gst_pad_set_query_function (self->sink, conv_sink_query);
  gst_pad_use_fixed_caps (self->src);
  gst_element_add_pad (GST_ELEMENT (self), self->sink);
  gst_element_add_pad (GST_ELEMENT (self), self->src);
}

static void
hdr10plus_conv_class_init (Hdr10PlusConvClass * klass)
{
  GstElementClass *element = GST_ELEMENT_CLASS (klass);

  G_OBJECT_CLASS (klass)->finalize = conv_finalize;
  element->change_state = conv_change_state;
  gst_element_class_add_static_pad_template (element, &conv_sink_template);
  gst_element_class_add_static_pad_template (element, &conv_src_template);
  gst_element_class_set_static_metadata (element,
      "HDR10+ to Dolby Vision Profile 8.1 converter",
      "Codec/Converter/Video",
      "Converts ST 2094-40 HDR10+ SEI metadata to Dolby Vision Profile 8.1 RPU",
      "webos-hdr10plus-dv");
}

/* --------------------------------------------------------- hdr10plusparse */

typedef struct {
  GstBin parent;
  Hdr10PlusConv *conv;
} Hdr10PlusParse;

typedef struct {
  GstBinClass parent;
} Hdr10PlusParseClass;

static GType hdr10plus_parse_get_type (void);
G_DEFINE_TYPE (Hdr10PlusParse, hdr10plus_parse, GST_TYPE_BIN)

static GstStaticPadTemplate parse_sink_template = GST_STATIC_PAD_TEMPLATE ("sink",
    GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS ("video/x-h265"));

static GstStaticPadTemplate parse_src_template = GST_STATIC_PAD_TEMPLATE ("src",
    GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS ("video/x-h265, parsed = (boolean) true"));

static void
hdr10plus_parse_init (Hdr10PlusParse * self)
{
  GstElement *parser = gst_element_factory_make ("h265parse", NULL);
  GstPad *sinkpad;

  self->conv = g_object_new (hdr10plus_conv_get_type (), NULL);
  gst_bin_add (GST_BIN (self), GST_ELEMENT (self->conv));
  if (!parser) {
    GST_ERROR_OBJECT (self, "failed to create inner h265parse");
    return;
  }
  gst_bin_add (GST_BIN (self), parser);
  gst_element_link (parser, GST_ELEMENT (self->conv));

  sinkpad = gst_element_get_static_pad (parser, "sink");
  gst_element_add_pad (GST_ELEMENT (self), gst_ghost_pad_new_from_template ("sink",
          sinkpad, gst_static_pad_template_get (&parse_sink_template)));
  gst_object_unref (sinkpad);
  gst_element_add_pad (GST_ELEMENT (self), gst_ghost_pad_new_from_template ("src",
          self->conv->src, gst_static_pad_template_get (&parse_src_template)));
}

static void
hdr10plus_parse_class_init (Hdr10PlusParseClass * klass)
{
  GstElementClass *element = GST_ELEMENT_CLASS (klass);

  gst_element_class_add_static_pad_template (element, &parse_sink_template);
  gst_element_class_add_static_pad_template (element, &parse_src_template);
  gst_element_class_set_static_metadata (element,
      "HDR10+ to Dolby Vision Profile 8.1 parser",
      "Codec/Parser/Converter/Video",
      "Wraps h265parse to convert HDR10+ dynamic metadata into Dolby Vision Profile 8.1",
      "webos-hdr10plus-dv");
}

static gboolean
plugin_init (GstPlugin * plugin)
{
  GST_DEBUG_CATEGORY_INIT (hdr10plusdv_debug, "hdr10plusdv", 0,
      "HDR10+ to Dolby Vision Profile 8.1");
  /* Above h265parse (GST_RANK_SECONDARY = 128), below dovifelparse (140). */
  return gst_element_register (plugin, "hdr10plusparse", GST_RANK_SECONDARY + 6,
      hdr10plus_parse_get_type ());
}

GST_PLUGIN_DEFINE (GST_VERSION_MAJOR, GST_VERSION_MINOR,
    hdr10plusdv,
    "On-the-fly HDR10+ to Dolby Vision Profile 8.1 converter",
    plugin_init,
    VERSION,
    "LGPL",
    GST_PACKAGE_NAME,
    GST_PACKAGE_ORIGIN)
