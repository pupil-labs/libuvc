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

`uvc_frame_t.capture_time` estimates host monotonic time. The first PTS anchors
the stream using host transfer timing and the device clock in SCR when available.
Frame spacing uses the negotiated `dwClockFrequency`. Clock drift accumulates
over time. Missing or implausible PTS values can produce interpolated times.
Before the clock starts, `capture_time` is zero.

For external synchronization, check `frame->has_pts` before using `frame->pts`.
This is the raw 32-bit device counter, including zero and wraparound. Presence
does not guarantee plausibility. The raw value is never interpolated.

Rebuild native clients against libuvc 0.2.0. The new fields can change the
size of `uvc_frame_t` on 32-bit targets. Zero-initialize caller-supplied frames.

Run the timestamp tests from the project root without connecting a camera.

    cmake -S . -B build
    cmake --build build
    ctest --test-dir build -L offline --output-on-failure

Happy hacking!
