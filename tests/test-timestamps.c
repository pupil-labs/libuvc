#include <inttypes.h>
#include "libuvc/libuvc.h"
#include "libuvc/libuvc_internal.h"

void _uvc_process_payload(uvc_stream_handle_t *, uint8_t *, size_t, int);

#define CHECK(expr) do { if (!(expr)) { \
  fprintf(stderr, "%s:%d: %s (frame %u, timestamp %" PRId64 ")\n", \
          __func__, __LINE__, #expr, stream.hold_seq, stream.hold_frame_ts_us); \
  exit(1); } } while (0)

enum { PTS = 4, SCR = 8, EOF_BIT = 2, BOTH = PTS | SCR };
static const int64_t start = INT64_C(10000000000);
static const int transport_us = 1000;
static uvc_device_handle_t device;
static uvc_stream_handle_t stream;
static uint8_t buffers[2][32];

static void setup(uint32_t hz, uint32_t interval_100ns)
{
  memset(&stream, 0, sizeof(stream));
  stream.devh = &device;
  stream.seq = 1;
  stream.fid = -1;
  stream.cur_ctrl.dwClockFrequency = hz;
  stream.cur_ctrl.dwFrameInterval = interval_100ns;
  stream.outbuf = buffers[0];
  stream.holdbuf = buffers[1];
  stream.packets_per_iso_xfer = transport_us / 125 - 1;
  CHECK(pthread_mutex_init(&stream.cb_mutex, NULL) == 0);
  CHECK(pthread_cond_init(&stream.cb_cond, NULL) == 0);
}

static void teardown(void)
{
  CHECK(pthread_cond_destroy(&stream.cb_cond) == 0);
  CHECK(pthread_mutex_destroy(&stream.cb_mutex) == 0);
}

static void packet(int flags, uint32_t pts, uint32_t scr, int64_t arrival)
{
  uint8_t data[13] = {2, (uint8_t)flags};
  if (flags & PTS) {
    INT_TO_DW(pts, data + 2);
    data[0] += 4;
  }
  if (flags & SCR) {
    uint8_t *p = data + data[0];
    INT_TO_DW(scr, p);
    data[0] += 6;
  }
  stream.transfer_time_us = arrival;
  _uvc_process_payload(&stream, data, data[0] + 1, 0);
}

static int64_t frame(int flags, uint32_t pts, uint32_t scr, int64_t elapsed_us)
{
  uint32_t seq = stream.seq;
  packet(flags | EOF_BIT | (seq & 1), pts, scr, start + transport_us + elapsed_us);
  CHECK(stream.hold_seq == seq);
  CHECK(stream.hold_has_pts == !!(flags & PTS));
  if (flags & PTS) CHECK(stream.hold_pts == pts);
  return stream.hold_frame_ts_us - start;
}

static void startup(void)
{
  setup(48000000, 100000);
  packet(1 | SCR | EOF_BIT, 0, 48000000, start);
  CHECK(stream.hold_frame_ts_us == 0);
  packet(SCR | EOF_BIT, 0, 48480000, start + 10000);
  CHECK(stream.hold_frame_ts_us == 0);
  CHECK(frame(BOTH, 48960000, 48960000, 20000) == 20000);
  CHECK(frame(PTS, 49440000, 0, 30000) == 30000);
  teardown();

  setup(48000000, 100000);
  CHECK(frame(PTS, 123456789, 0, 0) == 0);
  CHECK(frame(PTS, 123936789, 0, 10000) == 10000);
  teardown();

  setup(48000000, 100000);
  stream.packets_per_iso_xfer = 0;
  CHECK(frame(BOTH, 0u - 1200, 1200, 0) == transport_us - 50);
  teardown();

  setup(0, 100000);
  packet(1 | BOTH | EOF_BIT, 0, 0, start);
  CHECK(stream.hold_frame_ts_us == 0);
  teardown();
  setup(48000000, 0);
  packet(1 | BOTH | EOF_BIT, 0, 0, start);
  CHECK(stream.hold_frame_ts_us == 0);
  teardown();
}

static void headers(void)
{
  setup(48000000, 100000);
  uint8_t truncated[13] = {2, 1 | BOTH | EOF_BIT, 1, 2, 3, 4};
  stream.transfer_time_us = start;
  _uvc_process_payload(&stream, truncated, sizeof(truncated), 0);
  CHECK(stream.hold_frame_ts_us == 0 && !stream.hold_has_pts);
  packet(PTS, 48000000, 0, start);
  packet(SCR, 0, 48000000, start);
  packet(1, 0, 0, start + 1125);
  CHECK(stream.hold_seq == 2 && stream.hold_frame_ts_us == start);
  packet(1 | EOF_BIT, 0, 0, start + 11000);
  CHECK(stream.hold_frame_ts_us == start + 10000);
  teardown();

  setup(48000000, 100000);
  uint8_t short_scr[13] = {10, 1 | BOTH | EOF_BIT, 0, 0, 0, 1, 0, 0, 0, 2};
  stream.transfer_time_us = start + 1000;
  _uvc_process_payload(&stream, short_scr, sizeof(short_scr), 0);
  CHECK(stream.hold_frame_ts_us == start);
  teardown();

  setup(48000000, 100000);
  uint8_t header_only[12] = {12, BOTH, 1, 0, 0, 0, 2};
  _uvc_process_payload(&stream, header_only, sizeof(header_only), 0);
  packet(1 | EOF_BIT, 0, 0, start);
  CHECK(stream.hold_frame_ts_us == 0);
  CHECK(!stream.hold_has_pts && stream.hold_last_scr == 0);
  _uvc_process_payload(&stream, header_only, sizeof(header_only), 0);
  packet(EOF_BIT, 0, 0, start + 10000);
  CHECK(stream.hold_has_pts && stream.hold_pts == 1 && stream.hold_last_scr == 2);
  teardown();
}

static void raw_pts(void)
{
  uvc_frame_desc_t desc = {0};
  uvc_format_desc_t format = {0};
  uvc_streaming_interface_t iface = {0};
  uvc_device_info_t info = {0};
  desc.wWidth = desc.wHeight = 1;
  format.frame_descs = &desc;
  iface.format_descs = &format;
  info.stream_ifs = &iface;
  device.info = &info;

  setup(48000000, 100000);
  stream.running = 1;
  stream.frame_format = UVC_FRAME_FORMAT_YUYV;
  uvc_frame_t *copy = uvc_allocate_frame(0);
  uvc_frame_t *gray = uvc_allocate_frame(0);
  CHECK(copy && gray);
  /* PTS on the first packet only. Include a repeated value, then no PTS. */
  const uint32_t values[] = {0u - 480000, 0, 0, 960000, 0};
  for (unsigned i = 0; i < sizeof(values) / sizeof(*values); ++i) {
    int fid = stream.seq & 1;
    int present = i != 4;
    int64_t arrival = start + transport_us + 125 + i * 10000;
    packet(fid | (present ? PTS : 0), values[i], 0, arrival);
    packet(fid | EOF_BIT, 0, 0, arrival);
    uvc_frame_t *f = NULL;
    CHECK(uvc_stream_get_frame(&stream, &f, -1) == UVC_SUCCESS);
    CHECK(f && f->sequence == i + 1);
    CHECK(f->has_pts == present && f->pts == values[i]);
    CHECK(f->capture_time.tv_sec * INT64_C(1000000) + f->capture_time.tv_usec
          == start + i * 10000);
    CHECK(uvc_duplicate_frame(f, copy) == UVC_SUCCESS);
    CHECK(uvc_yuyv2y(copy, gray) == UVC_SUCCESS);
    CHECK(copy->has_pts == present && copy->pts == values[i]);
    CHECK(gray->has_pts == present && gray->pts == values[i]);
  }
  uvc_free_frame(copy);
  uvc_free_frame(gray);
  free(stream.frame.data);
  device.info = NULL;
  teardown();
}

static void rollover(void)
{
  setup(48000000, 100000);
  CHECK(frame(BOTH, 1200, 0u - 1200, 0) == 50);
  CHECK(frame(PTS, 481200, 0, 10000) == 10050);
  teardown();

  setup(48000000, 100000);
  CHECK(frame(BOTH, 0u - 960000, 0u - 960000, 0) == 0);
  CHECK(frame(PTS, 0, 0, 20000) == 20000);
  CHECK(frame(PTS, 480000, 0, 30000) == 30000);
  teardown();

  setup(90000000, 200000);
  CHECK(frame(BOTH, 0, 0, 0) == 0);
  CHECK(frame(PTS, 1800000, 0, 20000) == 20000);
  CHECK(frame(PTS, (uint32_t)UINT64_C(9000000000), 0, 100000000) == 100000000);
  teardown();
}

static void missing(void)
{
  setup(90000000, 200000);
  for (int i = 0; i < 10; ++i) {
    uint32_t p = (uint32_t)((i - 4) * 1800000);
    int flags = i >= 2 && i <= 5 ? SCR : BOTH;
    CHECK(frame(flags, p, p, i * 20000) == i * 20000);
  }
  teardown();
}

static void corrupt(void)
{
  setup(48000000, 100000);
  for (int i = 0; i < 20; ++i) {
    uint32_t p = 48000000 + 480000 * i;
    uint32_t wire = p;
    if (i == 3) wire -= 480000;
    if (i == 5) wire -= 9000000;
    if (i == 7) wire += 100000000;
    if (i == 9) wire += 480000;
    if (i == 11) wire = 0;
    CHECK(frame(BOTH, wire, p, i * 10000) == i * 10000);
  }
  teardown();
}

static void delayed(void)
{
  static const int arrivals[] = {0, 10, 20, 65, 66, 67, 70, 80};
  static const int captures[] = {0, 10, 20, 40, 50, 60, 70, 80};
  setup(48000000, 100000);
  for (unsigned i = 0; i < sizeof(arrivals) / sizeof(*arrivals); ++i) {
    uint32_t p = (uint32_t)((captures[i] - 35) * 48000);
    CHECK(frame(i ? PTS : BOTH, p, p, arrivals[i] * 1000) == captures[i] * 1000);
  }
  teardown();

  setup(90000000, 50000);
  CHECK(frame(BOTH, 0, 0, 0) == 0);
  for (int i = 1; i <= 23; ++i) {
    if (i == 19) continue;
    int arrival = i <= 20 ? 100000 + i * 50 : i * 5000;
    CHECK(frame(PTS, i * 450000, 0, arrival) == i * 5000);
  }
  teardown();
}

static void check_recovery(int ppm, uint32_t missing_frames, int recovery_step_us)
{
  const uint32_t actual_hz = 48000000 + 48 * ppm;
  const uint32_t resume = 34000 + missing_frames;
  setup(48000000, 100000);
  int64_t previous = 0;
  for (uint32_t i = 0; i < 90000; ++i) {
    uint32_t p = 48000000u + i * (actual_hz / 100);
    int missing = i >= 34000 && i < resume;
    int64_t current = frame(missing ? SCR : BOTH, p, p, (int64_t)i * 10000);
    int64_t expected = i == resume ? recovery_step_us : 10000;
    if (i) CHECK(llabs(current - previous - expected) <= 1);
    previous = current;
  }
  teardown();
}

static void nominal_rate(void)
{
  /* A +100 ppm device advances 1 us extra per frame, even after six minutes. */
  setup(48000000, 100000);
  for (uint32_t i = 0; i < 90000; ++i) {
    uint32_t p = i * 480048u;
    CHECK(frame(BOTH, p, p, (int64_t)i * 10000) == (int64_t)i * 10001);
  }
  teardown();
  check_recovery(-25, 4000, 9000);
  check_recovery(-100, 12000, 10000);
}

static void simulate(unsigned hz, unsigned fps, int ppm, unsigned hours)
{
  const int64_t actual_hz = hz + (int64_t)hz * ppm / 1000000;
  const unsigned length = hours * 3600 * fps;
  uint32_t seed = 0x5eed1234;
  int64_t previous = 0, last_capture = 0, arrival = -1;
  int64_t max_step_error = 0, max_phase_error = 0, last_good = 0;
  setup(hz, (10000000 + fps / 2) / fps);
  for (unsigned i = 0; i < length; ++i) {
    unsigned phase = i % 997;
    if (phase == 350 || phase == 351) continue;
    int64_t capture = ((int64_t)i * 1000000 + fps / 2) / fps;
    uint32_t p = 0xfff00000u + (uint32_t)((i * actual_hz + fps / 2) / fps);
    int missing = phase == 70 || phase == 71 || phase == 930;
    uint32_t wire = p;
    if (phase == 240) wire += hz;
    if (phase == 600) wire -= hz;
    seed = seed * 1664525u + 1013904223u;
    int64_t scheduled = capture + (i ? seed % 1200 : 0);
    if (phase == 352)
      scheduled += 25000;
    arrival = scheduled > arrival ? scheduled : arrival + 100;
    int64_t current = frame(missing ? SCR : BOTH, wire, p, arrival);
    int64_t nominal = ((int64_t)i * (1000000 + ppm) + fps / 2) / fps;
    int64_t phase_error = llabs(current - nominal);
    if (phase_error > max_phase_error) max_phase_error = phase_error;
    int64_t step = current - previous;
    int64_t error = llabs(step - (capture - last_capture));
    if (error > max_step_error) max_step_error = error;
    if (i) CHECK(step > 0);
    int64_t drift_100ppm = (capture - last_good + 9999) / 10000;
    CHECK(error <= 4 + drift_100ppm);
    if (!missing && wire == p) last_good = capture;
    previous = current;
    last_capture = capture;
  }
  printf("%u Hz, %u fps, %+d ppm: max step error %" PRId64
         " us, max error from nominal conversion %" PRId64 " us\n",
         hz, fps, ppm, max_step_error, max_phase_error);
  CHECK(max_phase_error <= 10);
  teardown();
}

static void long_run(void)
{
  simulate(24000000, 30, -100, 2);
  simulate(90000000, 50, 75, 2);
  simulate(48000000, 100, 50, 2);
  simulate(48000000, 200, -25, 2);
  setup(90000000, 200000);
  for (unsigned i = 0; i < 32 * 3600 * 50; ++i) {
    uint32_t p = i * 1800000u;
    int64_t capture = (int64_t)i * 20000;
    CHECK(frame(BOTH, p, p, capture) == capture);
  }
  teardown();
}

int main(int argc, char **argv)
{
  CHECK(argc == 2);
  if (!strcmp(argv[1], "startup")) startup();
  else if (!strcmp(argv[1], "headers")) headers();
  else if (!strcmp(argv[1], "rollover")) rollover();
  else if (!strcmp(argv[1], "missing")) missing();
  else if (!strcmp(argv[1], "corrupt")) corrupt();
  else if (!strcmp(argv[1], "delayed")) delayed();
  else if (!strcmp(argv[1], "nominal")) nominal_rate();
  else if (!strcmp(argv[1], "raw_pts")) raw_pts();
  else if (!strcmp(argv[1], "long")) long_run();
  else return 2;
  return 0;
}
