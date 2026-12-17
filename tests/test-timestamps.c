#include <inttypes.h>
#include "libuvc/libuvc.h"
#include "libuvc/libuvc_internal.h"

void LIBUSB_CALL _uvc_stream_callback(struct libusb_transfer *);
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
  CHECK(stream.hold_frame_ts_us == 0);
  packet(PTS, 48000000, 0, start);
  packet(SCR, 0, 48000000, start);
  packet(1, 0, 0, start + 1000);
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
  uint8_t header_only[12] = {12, BOTH, 48};
  _uvc_process_payload(&stream, header_only, sizeof(header_only), 0);
  packet(1 | EOF_BIT, 0, 0, start);
  CHECK(stream.hold_frame_ts_us == 0);
  _uvc_process_payload(&stream, header_only, sizeof(header_only), 0);
  packet(EOF_BIT, 0, 0, start + 10000);
  CHECK(stream.hold_frame_ts_us == start + 10000 - transport_us + 1);
  teardown();
}

static void packet_timing(void)
{
  /* A long sequence of startup headers precedes the first image. An STC
   * sampled near EOF already accounts for the time since frame start. */
  setup(48000000, 333333);
  uint8_t header[8] = {8, 1 | SCR};
  for (int i = 0; i < 2100; ++i) {
    INT_TO_DW(i * 6000, header + 2);
    _uvc_process_payload(&stream, header, sizeof(header), 0);
  }
  packet(1 | BOTH, 0, 0, start);
  packet(1 | BOTH | EOF_BIT, 0, 1536000, start + 32000 + transport_us);
  CHECK(stream.hold_frame_ts_us == start);
  teardown();

  /* Repeated copies of a single STC still refer to the first packet. */
  setup(48000000, 100000);
  packet(1 | BOTH, 0, 0, start + transport_us);
  uint8_t repeat[13] = {12, 1 | BOTH | EOF_BIT};
  _uvc_process_payload(&stream, repeat, sizeof(repeat), 1);
  CHECK(stream.hold_frame_ts_us == start);
  teardown();
}

static void iso_slots(void)
{
  setup(90000000, 200000);
  stream.packets_per_iso_xfer = 8;
  uint8_t data[8][13] = {0};
  struct libusb_transfer *transfer = libusb_alloc_transfer(8);
  CHECK(transfer);
  libusb_fill_iso_transfer(transfer, NULL, 0, data[0], sizeof(data), 8,
                           _uvc_stream_callback, &stream, 0);
  libusb_set_iso_packet_lengths(transfer, sizeof(data[0]));
  data[2][0] = 12;
  data[2][1] = 1 | BOTH;
  transfer->iso_packet_desc[2].actual_length = sizeof(data[2]);
  transfer->iso_packet_desc[3].status = LIBUSB_TRANSFER_ERROR;
  _uvc_stream_callback(transfer);

  transfer->iso_packet_desc[2].actual_length = 0;
  data[4][0] = 12;
  data[4][1] = 1 | BOTH | EOF_BIT;
  transfer->iso_packet_desc[4].actual_length = sizeof(data[4]);
  _uvc_stream_callback(transfer);
  CHECK(stream.hold_bytes == 2);
  CHECK(stream.transfer_time_us - stream.hold_frame_ts_us == (7 + 8) * 125);
  libusb_free_transfer(transfer);
  teardown();
}

static void header_eof(void)
{
  setup(90000000, 200000);
  packet(1 | BOTH, 0, 0, start + transport_us);
  uint8_t eof[2] = {2, 1 | EOF_BIT};
  _uvc_process_payload(&stream, eof, sizeof(eof), 1);
  CHECK(stream.hold_seq == 1 && stream.hold_bytes == 1);
  CHECK(stream.hold_frame_ts_us == start);
  _uvc_process_payload(&stream, eof, sizeof(eof), 2);
  CHECK(stream.hold_seq == 1);
  CHECK(frame(BOTH, 1800000, 1800000, 20000) == 20000);
  teardown();
}

static void bad_scr(void)
{
  for (int sign = -1; sign <= 1; sign += 2) {
    setup(90000000, 200000);
    for (uint32_t i = 0; i <= 3000; ++i) {
      uint32_t pts = i * 1800000u;
      uint32_t stc = i == 0 ? pts + sign * 180000000 : pts;
      CHECK(frame(BOTH, pts, stc, i * 20000) == i * 20000);
    }
    CHECK(stream.clock.points > 0);
    teardown();
  }
}

static void repeated_scr(void)
{
  setup(48000000, 50000);
  for (uint32_t i = 0; i < 4000; ++i) {
    uint32_t pts = i * 240000;
    uint32_t stc = (i - i % 13) * 240000;
    CHECK(frame(BOTH, pts, stc, i * 5000) == i * 5000);
    if (!i) CHECK(stream.clock.samples == 1);
  }
  CHECK(stream.clock.points > 0);
  teardown();
}

static void discontinuity(void)
{
  const int shifts[] = {100000, -100000, 1000000, -1000000, 1100000, -1100000, -5000000};
  for (unsigned j = 0; j < sizeof(shifts) / sizeof(*shifts); ++j) {
    setup(90000000, 100000);
    int flags = shifts[j] == -5000000 ? PTS : BOTH;
    for (int i = 0; i < 1200; ++i) {
      if (i == 505 || i == 1000) continue;
      int capture = i * 10000;
      uint32_t pts = 90u * (capture + (i >= 500 ? shifts[j] : 0));
      CHECK(frame(flags, pts, pts, capture) == capture);
    }
    teardown();
  }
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
    if (i == 17) continue;
    uint32_t p = 48000000 + 480000 * i;
    uint32_t wire = p;
    if (i == 3) wire -= 480000;
    if (i == 5) wire -= 9000000;
    if (i == 7) wire += 100000000;
    if (i == 9) wire += 480000;
    if (i == 11) wire = 0;
    if (i >= 13 && i < 17) wire += 48000000;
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
    int64_t current = frame(missing ? SCR : PTS, p, p, (int64_t)i * 10000);
    int64_t expected = i == resume ? recovery_step_us : 10000;
    if (i) CHECK(llabs(current - previous - expected) <= 1);
    previous = current;
  }
  CHECK(!stream.clock.points);
  teardown();
}

static void calibration(void)
{
  check_recovery(-25, 4000, 9000);
  check_recovery(-100, 12000, 10000);

  /* The first callback is late. Correct it gradually, even if SCR stops
   * just after the first window. PTS-only frames must not extend the slew. */
  setup(48000000, 100000);
  int64_t previous = 0;
  for (uint32_t i = 0; i < 3000; ++i) {
    uint32_t p = i * 480000u;
    int64_t capture = i * 10000;
    int64_t current = frame(i <= 50 ? BOTH : PTS, p, p, capture + (i ? 0 : 400));
    if (i <= 50) CHECK(current == capture + 400);
    if (i) CHECK(llabs(current - previous - 10000) <= 3);
    if (i >= 250) CHECK(current == capture);
    previous = current;
  }
  teardown();

  /* Changing packet positions and signed SCR deltas must not look like drift. */
  for (int ppm = -50; ppm <= 50; ppm += 100) {
    setup(48000000, 100000);
    for (uint32_t i = 0; i < 12000; ++i) {
      uint32_t p = i * (480000 + 48 * ppm / 100);
      int64_t capture = i * 10000;
      int extra = (i / 1000) % 8;
      int offset = (int)(i % 5) * 50 - 100;
      stream.packets_per_iso_xfer = transport_us / 125 - 1 + extra;
      int64_t current = frame(BOTH, p, p - offset * 48, capture + extra * 125 - offset);
      if (i) CHECK(llabs(current - previous - 10000) <= 4);
      if (i > 3100) CHECK(llabs(current - capture) <= 3);
      previous = current;
    }
    teardown();
  }
}

static void simulate(unsigned hz, unsigned fps, int ppm, unsigned hours)
{
  const int64_t actual_hz = hz + (int64_t)hz * ppm / 1000000;
  const unsigned length = hours * 3600 * fps;
  uint32_t seed = 0x5eed1234;
  int64_t previous = 0, last_capture = 0, arrival = -1;
  int64_t max_step_error = 0, max_phase_error = 0, last_good = 0;
  int64_t startup_error = 0;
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
    int64_t step = current - previous;
    int64_t error = llabs(step - (capture - last_capture));
    if (error > max_step_error) max_step_error = error;
    int64_t *peak = capture < 31000000 ? &startup_error : &max_phase_error;
    if (llabs(current - capture) > *peak) *peak = llabs(current - capture);
    if (i) CHECK(step > 0);
    int64_t drift_bound = ((capture - last_good) * 350 + 999999) / 1000000;
    CHECK(error <= 4 + drift_bound);
    if (!missing && wire == p) last_good = capture;
    previous = current;
    last_capture = capture;
  }
  printf("%u Hz, %u fps, %+d ppm: max step error %" PRId64
         " us, max startup error %" PRId64 " us, max settled error %" PRId64 " us\n",
         hz, fps, ppm, max_step_error, startup_error, max_phase_error);
  CHECK(startup_error <= 1000 && max_phase_error <= 1000);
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
  else if (!strcmp(argv[1], "packets")) packet_timing();
  else if (!strcmp(argv[1], "slots")) iso_slots();
  else if (!strcmp(argv[1], "eof")) header_eof();
  else if (!strcmp(argv[1], "bad_scr")) bad_scr();
  else if (!strcmp(argv[1], "repeated_scr")) repeated_scr();
  else if (!strcmp(argv[1], "discontinuity")) discontinuity();
  else if (!strcmp(argv[1], "rollover")) rollover();
  else if (!strcmp(argv[1], "missing")) missing();
  else if (!strcmp(argv[1], "corrupt")) corrupt();
  else if (!strcmp(argv[1], "delayed")) delayed();
  else if (!strcmp(argv[1], "calibration")) calibration();
  else if (!strcmp(argv[1], "long")) long_run();
  else return 2;
  return 0;
}
