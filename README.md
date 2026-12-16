# Nitida

Nitida is an Android camera app that brings HDR+-style RAW burst fusion to phones with a Camera2 RAW sensor.
It is developed and tested on the Nothing Phone (2a).

When you press the shutter, Nitida:

1. captures a burst of 8 RAW frames;
2. aligns them with tile-based pyramid alignment;
3. merges them with a Wiener filter in the frequency domain, using a noise model measured on each burst;
4. develops the result in native C++: demosaicing, local tone mapping by exposure fusion, a daylight/night
   look that depends on scene brightness, skin-tone protection, clarity and sharpening scaled to the residual
   noise, and multi-frame super-resolution for zoom.

**Status: experimental.** The tuning has been done on a single device.

## Based on Open Camera

Nitida is a fork of [Open Camera](https://opencamera.org.uk/) by Mark Harman
(source: `https://git.code.sf.net/p/opencamera/code`), licensed under the GNU GPL v3.
Nitida is distributed under the same license; see [`gpl-3.0.txt`](gpl-3.0.txt).

The full history of Open Camera is kept in this repository. The Nitida changes are in the commits on top of it.
The main additions are:

- `app/src/main/cpp/nitida/`: the burst pipeline (portable C++17);
- `NitidaProcessor.java` and `NitidaNative.java`;
- the **Nitida** photo mode;
- `tools/desktop/`: the same pipeline as a desktop tool, for tuning on DNG bursts.

Nitida has a new name, icon and visual style. It uses its own application id, so it installs alongside
Open Camera.

## Building

Build it like Open Camera, with Android Studio or `./gradlew assembleDebug`. You also need the Android NDK and
CMake for the native library.

The design notes, the tuning log and the build and tuning commands are in [`NITIDA.md`](NITIDA.md)
(in Italian).
