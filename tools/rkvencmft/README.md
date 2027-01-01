# rkvencmft

Lets Windows programs record H.264 and HEVC with the RK3588's video encoder. It
is two hardware encoders for Media Foundation (MFT) in one DLL, on top of
[rkvenc](../../drivers/video/rkvenc). The image for the Indiedroid Nova turns it
on at the first sign-in; elsewhere it is experimental and off until you do it.
Users: [video-encoder.md](../../docs/video-encoder.md), with `encoder.ps1`. By
hand:

## Use

1. Install the driver as its [README](../../drivers/video/rkvenc/README.md)
   says, from the CI artifact `rkvenc-signed-arm64`.
2. Let programs open the driver (`UserAccess` in the same README): 1 for
   desktop programs, 2 for apps from the Store such as Camera.
3. In an administrator prompt in the folder of the artifact:

       rkvencmft-tool register
       rkvencmft-tool test
       rkvencmft-tool record out.mp4

4. For example with ffmpeg:

       ffmpeg -i in.mp4 -c:v h264_mf -hw_encoding 1 -b:v 6M out.mp4

`rkvencmft-tool unregister` removes it. If the driver is missing or refuses a
program, the program goes on to another encoder.

## Which programs use it

- Programs that ask for a hardware encoder, such as ffmpeg with
  `-hw_encoding 1`.
- Programs that write MP4 with Windows' own writer and hand it their graphics
  device. Without one Windows takes
  Microsoft's software encoder. `record`, `record --d3d` and
  `record --manager` show what Windows chose.
- Edge and Chrome refuse it, because Microsoft did not sign it. How to test
  them anyway, and what that costs, is in
  [VIDEO-ENCODE.md](../../docs/VIDEO-ENCODE.md#edge).

`rkvencmft-tool log on` makes every program that loads the encoder write down
what it asks for, `log show` prints it, `log off` ends it.

## What it does

- H.264 baseline, main and high profile, HEVC Main profile, 64x64 to 4096x4096.
  NV12 (costs the least), I420 (IYUV), YV12, RGB32 and ARGB32, in system memory
  or in Direct3D 11 textures, which are copied. For a graphics device without
  NV12 textures only RGB is offered.
  No B pictures, no 10 bit, no interlace.
- Constant, variable and peak limited bit rate (an easy picture takes less;
  nothing is padded), or a fixed quality or QP. The
  rate, QP limits and quality can change at any picture.
- Key pictures on request; otherwise one every two seconds unless the program
  sets the GOP size.
- After an encoder error the picture is encoded once more as a key picture.

`./build.sh` builds it on Linux: one DLL for ARM64 and x64 programs, one for
32-bit programs, and the tool.

MIT licensed. `simdevice.cpp` stands in for the hardware in CI.
