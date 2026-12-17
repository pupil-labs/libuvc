`libuvc` is a cross-platform library for USB video devices, built atop `libusb`.
It enables fine-grained control over USB video devices exporting the standard USB Video Class
(UVC) interface, enabling developers to write drivers for previously unsupported devices,
or just access UVC devices in a generic fashion.

## Getting and Building libuvc

Prerequisites: You will need `libusb` and [CMake](http://www.cmake.org/) installed.

To build, you can just run these shell commands:

    git clone https://github.com/pupil-labs/libuvc
    cd libuvc
    mkdir build
    cd build
    cmake .. 
    make && sudo make install

and you're set! If you want to change the build configuration, you can edit `CMakeCache.txt`
in the build directory, or use a CMake GUI to make the desired changes.

## Developing with libuvc

The documentation for `libuvc` can currently be found at https://int80k.com/libuvc/doc/.

### Frame timestamps

`uvc_frame_t.capture_time` estimates host monotonic time. It is zero until the
first presentation timestamp (PTS). Frame spacing follows the device counter
across wraps. Missing or implausible PTS values are interpolated using the
negotiated frame interval. After five rejected timestamps advancing within
12.5% of that interval, libuvc resumes tracking from the new counter value.
Frame losses during interpolation can go undetected. The negotiated frame
interval must reflect the actual cadence. A camera running more than twice
as fast as negotiated can stay in interpolation indefinitely.

When the camera supplies source clock references (SCR), libuvc estimates drift
from packet timing and the difference between PTS and the device clock in SCR.
If successive frames repeat the same device clock value (STC), only the first
can update the clock estimate. Frame spacing still follows PTS. An SCR more
than two frame intervals from PTS is ignored. USB time includes empty and
failed slots since the first packet carrying the current clock value.
After the first median at 0.5 seconds, libuvc uses 2-second windows
during startup and 10-second windows once the history is full. Corrections affect
future frame intervals only and are limited to 250 ppm. Without SCR, the
stream starts at the negotiated clock rate and retains the last estimated
rate if SCR stops. USB and camera latency can leave a fixed offset.
No adjustment for exposure duration is applied.

Standalone builds enable tests by default. Use `-DBUILD_TESTING=ON` to
enable them in a parent build. To run the offline tests without a camera, use

    cmake -S . -B build
    cmake --build build
    ctest --test-dir build -L offline --output-on-failure

Happy hacking!
