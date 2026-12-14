// Feed synthetic headers into the real packet parser without opening a camera.
#undef NDEBUG // Keep the regression checks active in Release builds.
#include "libuvc/libuvc.h"
#include "libuvc/libuvc_internal.h"

void _uvc_process_payload(uvc_stream_handle_t *, uint8_t *, size_t, int);

static uvc_device_handle_t dev;
static uint8_t pixels[2][4];
static uvc_stream_handle_t s;

static void start(int quirk)
{
  memset(&s, 0, sizeof s);
  s.neon_scr.enabled = quirk;
  s.devh = &dev;
  s.seq = 1;
  s.outbuf = pixels[0];
  s.holdbuf = pixels[1];
  s.fid = -1;
  s.corrected_clock_freq = 90000000;
  s.cur_ctrl.dwFrameInterval = 200000;
  s.packets_per_iso_xfer = 8;
  s.cur_ctrl.dwClockFrequency = NEON_CLOCK_HZ;
  pthread_mutex_init(&s.cb_mutex, NULL);
  pthread_cond_init(&s.cb_cond, NULL);
}

static void stop(void)
{
  pthread_cond_destroy(&s.cb_cond);
  pthread_mutex_destroy(&s.cb_mutex);
}

static void send_frame(uint32_t pts, uint32_t stc, int reversed, int len, int flags)
{
  uint8_t buf[13] = {len, UVC_STREAM_EOF | flags | (s.seq & 1)};
  uint16_t sof = 2023;
  INT_TO_DW(pts, buf + 2);
  INT_TO_DW(stc, buf + (reversed ? 8 : 6));
  SHORT_TO_SW(sof, buf + (reversed ? 6 : 10));
  uint32_t seq = s.seq;
  _uvc_process_payload(&s, buf, len + 1, 0);
  assert(s.hold_seq == seq && s.hold_bytes == 1);
}

static void test_layout(int reversed, uint32_t origin)
{
  start(1);
  // One frame packet plus eight transfer slots, then 4500 ticks to PTS.
  const int64_t first = -9 * 125 + 50;
  for (unsigned i = 0; i < 5200; i++)
  {
    uint32_t pts = origin + i * 1800000U;
    send_frame(pts, pts - 4500U, reversed, 12, UVC_STREAM_PTS | UVC_STREAM_SCR);
    assert(s.hold_last_scr == pts - 4500U);
    assert(s.hold_pts == pts);
    if (i == 0 && origin == 0)
      assert(!s.neon_scr.anchored && !s.hold_frame_ts_us);
    else
      assert(s.neon_scr.anchored);
    // Allow the first valid reference to initialize the generic clock.
    if (i >= 2)
      assert(llabs(s.hold_frame_ts_us - first - 20000LL * (i - (origin == 0))) <= 1);
  }
  stop();
}

static void test_device_selection(void)
{
  struct libusb_device_descriptor d = {0};
  d.idVendor = 0x16d0;
  d.idProduct = 0x146c;
  d.bcdDevice = 0x0021;
  assert(neon_scr_quirk(&d, 1, 90000000));
  assert(neon_scr_quirk(&d, 0, 90000000));
  assert(!neon_scr_quirk(&d, 2, 90000000));
  assert(!neon_scr_quirk(&d, 1, 48000000));
  d.bcdDevice++;
  assert(!neon_scr_quirk(&d, 1, 90000000));
  d.bcdDevice--;
  d.idProduct++;
  assert(!neon_scr_quirk(&d, 1, 90000000));
  d.idProduct--;
  d.idVendor++;
  assert(!neon_scr_quirk(&d, 1, 90000000));

  // An unrelated device always uses the first four SCR bytes as STC.
  start(0);
  send_frame(90000000, 89995500, 1, 12, UVC_STREAM_PTS | UVC_STREAM_SCR);
  assert(s.hold_last_scr == (89995500U << 16 | 2023));
  assert(!s.neon_scr.anchored);
  stop();

  start(0);
  send_frame(90000000, 89995500, 0, 12, UVC_STREAM_PTS | UVC_STREAM_SCR);
  assert(s.hold_last_scr == 89995500 && !s.neon_scr.anchored);
  send_frame(91800000, 91795500, 0, 12, UVC_STREAM_PTS | UVC_STREAM_SCR);
  assert(s.hold_last_scr == 91795500);
  stop();
}

static void test_first_reference(void)
{
  const int timing = UVC_STREAM_PTS | UVC_STREAM_SCR;
  start(1);
  for (int size = 2; size < 12; ++size)
  {
    // The byte after the declared header belongs to the image.
    send_frame(90000000, 89995500, 1, size, timing);
    assert(s.hold_pts == (size < 6 ? 0 : 90000000));
    assert(!s.neon_scr.anchored && !s.hold_frame_ts_us);
  }
  send_frame(90000000, 0, 1, 6, UVC_STREAM_PTS);
  assert(!s.neon_scr.anchored && !s.hold_frame_ts_us);
  // STC = 0 and STC = 2023 are both plausible for PTS = 4500.
  send_frame(4500, 0, 1, 12, timing);
  assert(!s.neon_scr.anchored && !s.hold_frame_ts_us);
  // One USB microframe plus 1 us (11340 ticks) is the inclusive bound.
  send_frame(90000000, 89988659, 1, 12, timing);
  assert(!s.neon_scr.anchored && !s.hold_frame_ts_us);
  send_frame(90000000, 89988660, 1, 12, timing);
  assert(s.hold_last_scr == 89988660 && s.neon_scr.anchored);
  stop();

  // Both orders can also describe the same STC. Zero is a valid tick value.
  start(1);
  uint8_t zero[13] = {12, timing | UVC_STREAM_EOF | 1};
  _uvc_process_payload(&s, zero, sizeof zero, 0);
  assert(s.neon_scr.anchored && s.hold_last_scr == 0);
  stop();
}

static void test_split_headers(void)
{
  start(1);
  uint8_t scr[9] = {8, UVC_STREAM_SCR | 1};
  uint8_t pts[7] = {6, UVC_STREAM_PTS | UVC_STREAM_EOF | 1};
  uint16_t sof = 22;
  uint32_t p = 4294000000U;
  SHORT_TO_SW(sof, scr + 2);
  INT_TO_DW(p - 4500U, scr + 4);
  INT_TO_DW(p, pts + 2);
  _uvc_process_payload(&s, scr, sizeof scr, 0);
  _uvc_process_payload(&s, pts, sizeof pts, 1);
  assert(s.hold_last_scr == p - 4500U && s.neon_scr.anchored);

  // Once anchored, a missing SCR does not suppress normal PTS timing.
  send_frame(p + 1800000U, 0, 1, 6, UVC_STREAM_PTS);
  assert(s.neon_scr.anchored && s.hold_frame_ts_us != 0);
  stop();

  // A header-only frame must not contribute an SCR to a different FID.
  start(1);
  scr[1] = UVC_STREAM_SCR;
  _uvc_process_payload(&s, scr, 8, 0);
  _uvc_process_payload(&s, pts, sizeof pts, 1);
  assert(s.hold_seq == 1 && !s.neon_scr.anchored && !s.hold_frame_ts_us);
  stop();

  // Even a plausible STC is invalid when the SOF uses reserved bits.
  start(1);
  sof = 2048;
  SHORT_TO_SW(sof, scr + 2);
  pts[1] = UVC_STREAM_PTS;
  scr[1] = UVC_STREAM_SCR | UVC_STREAM_EOF;
  _uvc_process_payload(&s, pts, sizeof pts, 0);
  _uvc_process_payload(&s, scr, sizeof scr, 1);
  assert(s.hold_seq == 1 && !s.neon_scr.anchored && !s.hold_frame_ts_us);
  sof = 2047;
  SHORT_TO_SW(sof, scr + 2);
  pts[1] |= UVC_STREAM_FID;
  scr[1] |= UVC_STREAM_FID;
  _uvc_process_payload(&s, pts, sizeof pts, 0);
  _uvc_process_payload(&s, scr, sizeof scr, 1);
  assert(s.hold_last_scr == p - 4500U && s.neon_scr.anchored);
  stop();
}

static void test_fid_without_eof(void)
{
  start(1);
  uint8_t buf[13] = {12, UVC_STREAM_PTS | UVC_STREAM_SCR};
  uint32_t pts = 90000000U;
  INT_TO_DW(pts, buf + 2);
  SHORT_TO_SW(12, buf + 6);
  INT_TO_DW(pts - 4500U, buf + 8);
  _uvc_process_payload(&s, buf, sizeof buf, 0);
  assert(!s.neon_scr.anchored && !s.hold_seq);
  uint8_t next[3] = {2, UVC_STREAM_FID};
  _uvc_process_payload(&s, next, sizeof next, 1);
  assert(s.neon_scr.anchored && s.hold_seq == 1 && s.hold_last_scr == 89995500U);
  assert(!s.neon_scr.fields);
  stop();
}

int main(void)
{
  test_device_selection();
  test_fid_without_eof();
  for (int reversed = 0; reversed <= 1; ++reversed)
  {
    test_layout(reversed, 0); // STC and PTS straddle rollover at startup.
    test_layout(reversed, 4200000000U);
  }
  test_first_reference();
  test_split_headers();
  return 0;
}
