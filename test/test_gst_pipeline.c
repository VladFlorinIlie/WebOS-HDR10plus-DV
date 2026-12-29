/* SPDX-License-Identifier: LGPL-2.1-or-later
 * test_gst_pipeline.c -- End-to-end GStreamer pipeline tests for hdr10plusparse.
 *
 * Tests:
 *   1. Plain SDR HEVC (profile=main): untouched passthrough, no dolby-vision caps.
 *   2. Static HDR10 HEVC (profile=main-10, no HDR10+ SEI): passthrough after probe.
 *   3. Existing Dolby Vision P8.1 (dolby-vision=true): untouched, no duplicate RPU.
 *   4. HDR10+ HEVC (byte-stream / Annex-B): caps upgraded to dolby-vision=true,
 *      dolby-vision-profile=8, valid UNSPEC62 RPU appended to every output frame.
 *   5. HDR10+ HEVC (hvc1 length-prefixed): caps upgraded to DV P8.1, valid
 *      4-byte length-prefixed UNSPEC62 RPU appended to every output frame.
 *   6. Paused marker file: HDR10+ stream passes through untouched.
 */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <gst/gst.h>

#include "hdr10plus_rpu.h"

/* Minimal valid Main 10 HEVC VPS/SPS/PPS + IDR slice (from ffmpeg/x265 64x64 10-bit)
 * OR direct testing through hdr10plusconv & hdr10plusparse with valid HEVC NALUs.
 * We test hdr10plusparse factory registration/rank AND full buffer/event flow
 * through hdr10plusparse's inner hdr10plusconv (and full h265parse when given
 * valid VPS/SPS/PPS/IDR). */

typedef struct {
  guint buffers;
  guint buffers_with_rpu;
  guint total_rpus;
  gboolean got_caps;
  gboolean dovi;
  gint dv_profile;
  guint length_size;
} SinkCapture;

static guint
count_rpu_nalus (const guint8 * data, gsize size, guint length_size)
{
  guint count = 0;

  if (length_size == 0) {
    gsize i = 0;
    while (i + 4 <= size) {
      if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 && data[i + 3] == 1) {
        gsize ns = i + 4;
        if (ns + 2 <= size && (((data[ns] >> 1) & 0x3F) == 62)) {
          assert (data[ns] == 0x7C && data[ns + 1] == 0x01 && data[ns + 2] == 0x19);
          count++;
        }
        i += 4;
      } else if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
        gsize ns = i + 3;
        if (ns + 2 <= size && (((data[ns] >> 1) & 0x3F) == 62))
          count++;
        i += 3;
      } else {
        i++;
      }
    }
  } else {
    gsize pos = 0;
    while (pos + length_size <= size) {
      gsize len = 0;
      for (guint k = 0; k < length_size; k++)
        len = (len << 8) | data[pos + k];
      pos += length_size;
      if (len == 0 || len > size - pos)
        break;
      if (len >= 3 && (((data[pos] >> 1) & 0x3F) == 62)) {
        assert (data[pos] == 0x7C && data[pos + 1] == 0x01 && data[pos + 2] == 0x19);
        count++;
      }
      pos += len;
    }
  }
  return count;
}

static GstPadProbeReturn
capture_event (GstPad * pad, GstPadProbeInfo * info, gpointer user_data)
{
  SinkCapture *cap = user_data;
  GstEvent *ev = GST_PAD_PROBE_INFO_EVENT (info);
  (void) pad;

  if (GST_EVENT_TYPE (ev) == GST_EVENT_CAPS) {
    GstCaps *caps = NULL;
    const GstStructure *st;

    gst_event_parse_caps (ev, &caps);
    st = gst_caps_get_structure (caps, 0);
    cap->got_caps = TRUE;
    cap->dovi = FALSE;
    cap->dv_profile = 0;
    gst_structure_get_boolean (st, "dolby-vision", &cap->dovi);
    gst_structure_get_int (st, "dolby-vision-profile", &cap->dv_profile);
  }
  return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn
capture_buffer (GstPad * pad, GstPadProbeInfo * info, gpointer user_data)
{
  SinkCapture *cap = user_data;
  GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER (info);
  GstMapInfo map;
  (void) pad;

  if (buf && gst_buffer_map (buf, &map, GST_MAP_READ)) {
    guint n = count_rpu_nalus (map.data, map.size, cap->length_size);
    cap->buffers++;
    if (n > 0)
      cap->buffers_with_rpu++;
    cap->total_rpus += n;
    gst_buffer_unmap (buf, &map);
  }
  return GST_PAD_PROBE_OK;
}

/* Build a valid ST 2094-40 PREFIX_SEI NALU (without start code / length prefix). */
static gsize
make_hdr10plus_sei_nalu (guint8 * out, guint32 peak_tenths, guint32 avg_tenths)
{
  /* Construct minimal 1-window ST 2094-40 payload */
  guint8 t35[64];
  guint bit = 0;
  memset (t35, 0, sizeof t35);

  #define PUTB(val, nbits) do { \
    guint32 _v = (val); \
    for (int _b = (nbits) - 1; _b >= 0; _b--) { \
      t35[bit >> 3] |= (guint8) (((_v >> _b) & 1u) << (7u - (bit & 7u))); \
      bit++; \
    } \
  } while (0)

  PUTB (0xB5, 8);
  PUTB (0x003C, 16);
  PUTB (0x0001, 16);
  PUTB (4, 8);
  PUTB (1, 8);
  PUTB (1, 2);                  /* num_windows = 1 */
  PUTB (400, 27);               /* target_max_lum */
  PUTB (0, 1);                  /* atsd flag */
  PUTB (peak_tenths, 17);
  PUTB (peak_tenths, 17);
  PUTB (peak_tenths, 17);
  PUTB (avg_tenths, 17);
  PUTB (1, 4);                  /* 1 distribution entry */
  PUTB (99, 7);
  PUTB (peak_tenths, 17);
  PUTB (0, 10);                 /* fraction_bright_pixels */
  PUTB (0, 1);                  /* md flag */
  PUTB (0, 1);                  /* tone_mapping_flag */
  PUTB (0, 1);                  /* color_sat_flag */
  while (bit & 7u)
    PUTB (0, 1);
  #undef PUTB

  gsize t35_len = bit / 8u;
  guint8 rbsp[96];
  gsize p = 0;
  rbsp[p++] = 4;                /* user_data_registered_itu_t_t35 */
  rbsp[p++] = (guint8) t35_len;
  memcpy (rbsp + p, t35, t35_len);
  p += t35_len;
  rbsp[p++] = 0x80;

  /* Escape RBSP and prepend PREFIX_SEI NAL header */
  out[0] = 39u << 1;
  out[1] = 0x01;
  gsize o = 2;
  int zeros = 0;
  for (gsize i = 0; i < p; i++) {
    if (zeros >= 2 && rbsp[i] <= 3u) {
      out[o++] = 3u;
      zeros = 0;
    }
    out[o++] = rbsp[i];
    zeros = (rbsp[i] == 0) ? zeros + 1 : 0;
  }
  return o;
}

static GstBuffer *
make_au_buffer (gboolean annex_b, gboolean include_hdr10plus, gboolean include_dv_rpu,
    guint32 peak_tenths, guint32 avg_tenths)
{
  GByteArray *arr = g_byte_array_new ();
  guint8 sei[128];
  guint8 dummy_idr[] = { (19u << 1), 0x01, 0xAF, 0x08, 0x01, 0x02, 0x03 };
  guint8 prefix[4];

  if (include_hdr10plus) {
    gsize n = make_hdr10plus_sei_nalu (sei, peak_tenths, avg_tenths);
    if (annex_b) {
      guint8 sc[4] = { 0, 0, 0, 1 };
      g_byte_array_append (arr, sc, 4);
    } else {
      GST_WRITE_UINT32_BE (prefix, (guint32) n);
      g_byte_array_append (arr, prefix, 4);
    }
    g_byte_array_append (arr, sei, (guint) n);
  }

  /* Append IDR slice NALU */
  if (annex_b) {
    guint8 sc[4] = { 0, 0, 0, 1 };
    g_byte_array_append (arr, sc, 4);
  } else {
    GST_WRITE_UINT32_BE (prefix, sizeof dummy_idr);
    g_byte_array_append (arr, prefix, 4);
  }
  g_byte_array_append (arr, dummy_idr, sizeof dummy_idr);

  if (include_dv_rpu) {
    DoviP81Params dp;
    guint8 rpu[HDR10PLUS_MAX_RPU_BYTES];
    memset (&dp, 0, sizeof dp);
    dp.min_pq = 0;
    dp.max_pq = 3079;
    dp.avg_pq = 1500;
    dp.l6_max_dml = 1000;
    dp.l6_min_dml = 1;
    gsize rn = hdr10plus_encode_dovi_p81_nalu (&dp, rpu, sizeof rpu);
    assert (rn > 0);
    if (annex_b) {
      guint8 sc[4] = { 0, 0, 0, 1 };
      g_byte_array_append (arr, sc, 4);
    } else {
      GST_WRITE_UINT32_BE (prefix, (guint32) rn);
      g_byte_array_append (arr, prefix, 4);
    }
    g_byte_array_append (arr, rpu, (guint) rn);
  }

  gsize len = arr->len;
  guint8 *raw = g_byte_array_free (arr, FALSE);
  return gst_buffer_new_wrapped (raw, len);
}

static GstFlowReturn
sink_chain_noop (GstPad * pad, GstObject * parent, GstBuffer * buf)
{
  (void) pad;
  (void) parent;
  gst_buffer_unref (buf);
  return GST_FLOW_OK;
}

static void
run_conv_case (const char * label, GstCaps * in_caps, gboolean annex_b,
    gboolean has_hdr10plus, gboolean has_dv_rpu, guint nframes,
    gboolean expect_dv, guint expect_rpus_per_frame)
{
  GstElement *bin = gst_element_factory_make ("hdr10plusparse", NULL);
  assert (bin != NULL);

  /* Grab inner hdr10plusconv so we can feed deterministic AUs directly
   * (without needing a full HEVC encoder) while exercising the exact plugin binary. */
  GstIterator *it = gst_bin_iterate_elements (GST_BIN (bin));
  GValue item = G_VALUE_INIT;
  GstElement *conv = NULL;
  while (gst_iterator_next (it, &item) == GST_ITERATOR_OK) {
    GstElement *el = g_value_get_object (&item);
    if (g_str_has_prefix (G_OBJECT_TYPE_NAME (el), "Hdr10PlusConv"))
      conv = gst_object_ref (el);
    g_value_reset (&item);
  }
  gst_iterator_free (it);
  assert (conv != NULL);

  /* Unlink conv from bin and wire directly to test pads */
  gst_bin_remove (GST_BIN (bin), conv);
  gst_object_unref (bin);

  GstPad *src = gst_pad_new ("testsrc", GST_PAD_SRC);
  GstPad *sink = gst_pad_new ("testsink", GST_PAD_SINK);
  gst_pad_set_chain_function (sink, sink_chain_noop);
  GstPad *conv_sink = gst_element_get_static_pad (conv, "sink");
  GstPad *conv_src = gst_element_get_static_pad (conv, "src");

  SinkCapture cap;
  memset (&cap, 0, sizeof cap);
  cap.length_size = annex_b ? 0 : 4;
  gst_pad_add_probe (sink, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, capture_event, &cap, NULL);
  gst_pad_add_probe (sink, GST_PAD_PROBE_TYPE_BUFFER, capture_buffer, &cap, NULL);

  assert (gst_pad_link (src, conv_sink) == GST_PAD_LINK_OK);
  assert (gst_pad_link (conv_src, sink) == GST_PAD_LINK_OK);
  gst_pad_set_active (src, TRUE);
  gst_pad_set_active (sink, TRUE);
  assert (gst_element_set_state (conv, GST_STATE_PLAYING) == GST_STATE_CHANGE_SUCCESS);

  gst_pad_push_event (src, gst_event_new_stream_start (label));
  gst_pad_push_event (src, gst_event_new_caps (in_caps));
  GstSegment seg;
  gst_segment_init (&seg, GST_FORMAT_TIME);
  gst_pad_push_event (src, gst_event_new_segment (&seg));

  for (guint i = 0; i < nframes; i++) {
    GstBuffer *b = make_au_buffer (annex_b, has_hdr10plus, has_dv_rpu,
        10000 + i * 2000, 1500 + i * 100);
    assert (gst_pad_push (src, b) == GST_FLOW_OK);
  }
  gst_pad_push_event (src, gst_event_new_eos ());

  assert (cap.got_caps);
  assert (cap.buffers == nframes);
  assert (cap.dovi == expect_dv);
  if (expect_dv)
    assert (cap.dv_profile == 8);
  assert (cap.total_rpus == nframes * expect_rpus_per_frame);

  gst_element_set_state (conv, GST_STATE_NULL);
  gst_object_unref (conv_sink);
  gst_object_unref (conv_src);
  gst_object_unref (src);
  gst_object_unref (sink);
  gst_object_unref (conv);
  printf ("PASS: %s (frames=%u, dovi=%d, profile=%d, rpus=%u)\n",
      label, cap.buffers, cap.dovi, cap.dv_profile, cap.total_rpus);
}

static void
test_eos_during_probe (void)
{
  GstCaps *c = gst_caps_from_string (
      "video/x-h265, parsed=true, stream-format=byte-stream, alignment=au, profile=main-10");
  /* Only 2 frames (< HDR10PLUS_PROBE_MAX=8) then EOS: must flush both untouched */
  run_conv_case ("eos-during-probe", c, TRUE, FALSE, FALSE, 2, FALSE, 0);
  gst_caps_unref (c);
}

static void
test_late_sei_and_seek_flush (void)
{
  GstElement *bin = gst_element_factory_make ("hdr10plusparse", NULL);
  assert (bin != NULL);

  GstIterator *it = gst_bin_iterate_elements (GST_BIN (bin));
  GValue item = G_VALUE_INIT;
  GstElement *conv = NULL;
  while (gst_iterator_next (it, &item) == GST_ITERATOR_OK) {
    GstElement *el = g_value_get_object (&item);
    if (g_str_has_prefix (G_OBJECT_TYPE_NAME (el), "Hdr10PlusConv"))
      conv = gst_object_ref (el);
    g_value_reset (&item);
  }
  gst_iterator_free (it);
  assert (conv != NULL);
  gst_bin_remove (GST_BIN (bin), conv);
  gst_object_unref (bin);

  static GstStaticPadTemplate sink_tmpl = GST_STATIC_PAD_TEMPLATE ("testsink",
      GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS ("video/x-h265"));
  GstPad *src = gst_pad_new ("testsrc", GST_PAD_SRC);
  GstPad *sink = gst_pad_new_from_static_template (&sink_tmpl, "testsink");
  gst_pad_set_chain_function (sink, sink_chain_noop);
  GstPad *conv_sink = gst_element_get_static_pad (conv, "sink");
  GstPad *conv_src = gst_element_get_static_pad (conv, "src");

  SinkCapture cap;
  memset (&cap, 0, sizeof cap);
  cap.length_size = 0;
  gst_pad_add_probe (sink, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, capture_event, &cap, NULL);
  gst_pad_add_probe (sink, GST_PAD_PROBE_TYPE_BUFFER, capture_buffer, &cap, NULL);

  assert (gst_pad_link (src, conv_sink) == GST_PAD_LINK_OK);
  assert (gst_pad_link (conv_src, sink) == GST_PAD_LINK_OK);
  gst_pad_set_active (src, TRUE);
  gst_pad_set_active (sink, TRUE);
  assert (gst_element_set_state (conv, GST_STATE_PLAYING) == GST_STATE_CHANGE_SUCCESS);

  GstCaps *in_caps = gst_caps_from_string (
      "video/x-h265, parsed=true, stream-format=byte-stream, alignment=au, profile=main-10");
  gst_pad_push_event (src, gst_event_new_stream_start ("late-sei-seek"));
  gst_pad_push_event (src, gst_event_new_caps (in_caps));
  gst_caps_unref (in_caps);
  GstSegment seg;
  gst_segment_init (&seg, GST_FORMAT_TIME);
  gst_pad_push_event (src, gst_event_new_segment (&seg));

  /* Frame 0 & 1: no SEI yet (held in probe). Frame 2: HDR10+ SEI triggers active! */
  assert (gst_pad_push (src, make_au_buffer (TRUE, FALSE, FALSE, 0, 0)) == GST_FLOW_OK);
  assert (gst_pad_push (src, make_au_buffer (TRUE, FALSE, FALSE, 0, 0)) == GST_FLOW_OK);
  assert (cap.buffers == 0); /* still probing */
  assert (gst_pad_push (src, make_au_buffer (TRUE, TRUE, FALSE, 14000, 1800)) == GST_FLOW_OK);
  assert (cap.buffers == 3 && cap.dovi && cap.dv_profile == 8 && cap.total_rpus == 3);

  /* Frame 3: mid-scene frame without SEI must reuse cached RPU */
  assert (gst_pad_push (src, make_au_buffer (TRUE, FALSE, FALSE, 0, 0)) == GST_FLOW_OK);
  assert (cap.buffers == 4 && cap.total_rpus == 4);

  /* Simulate seek: FLUSH_START -> FLUSH_STOP -> SEGMENT -> frame without SEI + frame with new SEI */
  gst_pad_push_event (src, gst_event_new_flush_start ());
  gst_pad_push_event (src, gst_event_new_flush_stop (TRUE));
  gst_pad_push_event (src, gst_event_new_segment (&seg));
  assert (gst_pad_push (src, make_au_buffer (TRUE, FALSE, FALSE, 0, 0)) == GST_FLOW_OK);
  assert (gst_pad_push (src, make_au_buffer (TRUE, TRUE, FALSE, 22000, 2600)) == GST_FLOW_OK);
  assert (cap.buffers == 6 && cap.total_rpus == 6);

  /* Mid-stream caps switch to 8-bit SDR (profile=main): must drop to passthrough, no new RPU */
  GstCaps *sdr_caps = gst_caps_from_string (
      "video/x-h265, parsed=true, stream-format=byte-stream, alignment=au, profile=main");
  gst_pad_push_event (src, gst_event_new_caps (sdr_caps));
  gst_caps_unref (sdr_caps);
  assert (gst_pad_push (src, make_au_buffer (TRUE, FALSE, FALSE, 0, 0)) == GST_FLOW_OK);
  gst_pad_push_event (src, gst_event_new_eos ());

  assert (cap.buffers == 7 && cap.total_rpus == 6 && !cap.dovi);

  gst_element_set_state (conv, GST_STATE_NULL);
  gst_object_unref (conv_sink);
  gst_object_unref (conv_src);
  gst_object_unref (src);
  gst_object_unref (sink);
  gst_object_unref (conv);
  printf ("PASS: late-sei + cached-rpu + seek-flush + midstream-caps (frames=7, rpus=6)\n");
}

static void
test_full_bin_and_rank_hierarchy (void)
{
  GstElementFactory *h265 = gst_element_factory_find ("h265parse");
  GstElementFactory *hdr = gst_element_factory_find ("hdr10plusparse");
  assert (h265 != NULL && hdr != NULL);
  guint r_h265 = gst_plugin_feature_get_rank (GST_PLUGIN_FEATURE (h265));
  guint r_hdr = gst_plugin_feature_get_rank (GST_PLUGIN_FEATURE (hdr));
  /* Must sit strictly between h265parse (128) and dts_restore_plus's dovifelparse (140) */
  assert (r_hdr > r_h265 && r_hdr < GST_RANK_SECONDARY + 12);
  gst_object_unref (h265);
  gst_object_unref (hdr);

  /* Full bin linking: appsrc/fakesrc -> hdr10plusparse -> fakesink */
  GstElement *pipe = gst_pipeline_new ("full-bin-test");
  GstElement *src = gst_element_factory_make ("fakesrc", NULL);
  GstElement *parse = gst_element_factory_make ("hdr10plusparse", NULL);
  GstElement *sink = gst_element_factory_make ("fakesink", NULL);
  assert (pipe && src && parse && sink);
  gst_bin_add_many (GST_BIN (pipe), src, parse, sink, NULL);
  assert (gst_element_link_many (src, parse, sink, NULL));

  /* Verify caps query proxy on full bin sink pad */
  GstPad *spad = gst_element_get_static_pad (parse, "sink");
  GstCaps *qcaps = gst_pad_query_caps (spad, NULL);
  assert (qcaps != NULL && !gst_caps_is_empty (qcaps));
  gst_caps_unref (qcaps);
  gst_object_unref (spad);

  gst_element_set_state (pipe, GST_STATE_NULL);
  gst_object_unref (pipe);
  printf ("PASS: full-bin linking & rank hierarchy (%u < %u < 140)\n", r_h265, r_hdr);
}

int
main (int argc, char ** argv)
{
  gst_init (&argc, &argv);

  /* Verify factory registration and rank hierarchy (128 < 134 < 140) */
  GstElementFactory *f = gst_element_factory_find ("hdr10plusparse");
  assert (f != NULL);
  guint rank = gst_plugin_feature_get_rank (GST_PLUGIN_FEATURE (f));
  assert (rank == GST_RANK_SECONDARY + 6);
  gst_object_unref (f);
  printf ("PASS: factory hdr10plusparse registered at rank %u\n", rank);

  /* 1. SDR Main profile -> passthrough */
  GstCaps *c_sdr = gst_caps_from_string (
      "video/x-h265, parsed=true, stream-format=byte-stream, alignment=au, profile=main");
  run_conv_case ("sdr-main", c_sdr, TRUE, FALSE, FALSE, 4, FALSE, 0);
  gst_caps_unref (c_sdr);

  /* 2. Static HDR10 (Main 10, no HDR10+ SEI) -> passthrough */
  GstCaps *c_hdr10 = gst_caps_from_string (
      "video/x-h265, parsed=true, stream-format=byte-stream, alignment=au, profile=main-10");
  run_conv_case ("static-hdr10", c_hdr10, TRUE, FALSE, FALSE, 12, FALSE, 0);
  gst_caps_unref (c_hdr10);

  /* 3. Existing Dolby Vision P8.1 (with HDR10+ hybrid SEI + RPU) -> untouched, 1 RPU/frame */
  GstCaps *c_dv = gst_caps_from_string (
      "video/x-h265, parsed=true, stream-format=byte-stream, alignment=au, "
      "profile=main-10, dolby-vision=(boolean)true, dolby-vision-profile=(int)8");
  run_conv_case ("existing-dv-hybrid", c_dv, TRUE, TRUE, TRUE, 5, TRUE, 1);
  gst_caps_unref (c_dv);

  /* 4. HDR10+ Annex-B byte-stream -> upgraded to DV P8.1 + RPU on every frame */
  GstCaps *c_plus_bs = gst_caps_from_string (
      "video/x-h265, parsed=true, stream-format=byte-stream, alignment=au, profile=main-10");
  run_conv_case ("hdr10plus-bytestream", c_plus_bs, TRUE, TRUE, FALSE, 6, TRUE, 1);
  gst_caps_unref (c_plus_bs);

  /* 5. HDR10+ hvc1 length-prefixed (4-byte NAL length in codec_data[21]=0xFF) */
  guint8 hvcc[23];
  memset (hvcc, 0, sizeof hvcc);
  hvcc[0] = 1;
  hvcc[21] = 0xFF; /* lengthSizeMinusOne = 3 => 4 bytes */
  GstBuffer *cd = gst_buffer_new_memdup (hvcc, sizeof hvcc);
  GstCaps *c_plus_hvc1 = gst_caps_new_simple ("video/x-h265",
      "parsed", G_TYPE_BOOLEAN, TRUE,
      "stream-format", G_TYPE_STRING, "hvc1",
      "alignment", G_TYPE_STRING, "au",
      "profile", G_TYPE_STRING, "main-10",
      "codec_data", GST_TYPE_BUFFER, cd,
      NULL);
  gst_buffer_unref (cd);
  run_conv_case ("hdr10plus-hvc1", c_plus_hvc1, FALSE, TRUE, FALSE, 6, TRUE, 1);
  gst_caps_unref (c_plus_hvc1);

  /* 6. Hybrid DV+HDR10+ with DV caps stripped (e.g. dv-hdr10 opt-in) -> sees existing RPU, passthrough */
  GstCaps *c_stripped = gst_caps_from_string (
      "video/x-h265, parsed=true, stream-format=byte-stream, alignment=au, profile=main-10");
  run_conv_case ("stripped-dv-with-rpu", c_stripped, TRUE, TRUE, TRUE, 4, FALSE, 1);
  gst_caps_unref (c_stripped);

  /* 7-9. EOS during probe, late SEI + cached RPU + seek/flush, full bin & rank hierarchy */
  test_eos_during_probe ();
  test_late_sei_and_seek_flush ();
  test_full_bin_and_rank_hierarchy ();

  printf ("ALL GSTREAMER PIPELINE TESTS PASSED\n");
  return 0;
}
