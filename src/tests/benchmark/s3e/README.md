# S3E fixed-function reference

This Linux test links a private copy of the Qt emulator from a completed
CMake/Ninja build. Use the same source revision and compiler as that build.
The original program still runs under DynCom. A benchmark hook handles
the selected EGL, GLES and display configuration imports at their ARM
stubs. It uses desktop OpenGL fixed-function rendering on an offscreen
Mesa RGB565 surface with 16-bit depth. No browser shader or JavaScript
replacement runs in this process.

Use this only with a verified installation, an authenticated layout and
a disposable offline sandbox. The normal emulator build never includes
the hook. The reference covers a 320 by 240 surface and the calls used
by the tested S3E application. Unsupported imports continue into the guest.
This is a deterministic reference for the hardware graphics path. It does
not measure the speed of the original phone.

```sh
python3 src/tests/benchmark/s3e/build.py --qt-build "$QT_BUILD" \
  --layout "$LAYOUT" --stop-us 113500000 --output "$NEW_BUILD"
```

The layout is JSON with integer fields `asid`, `first` and `last` for the
process and inclusive eight-byte import table range. `imports` maps API
names to absolute ARM stub addresses. `section`, `raster`, `transform` and
`lighting` identify the hardware rendering configuration queries.
`empty` and `renderer` are the guest addresses of the two strings used
for the EGL and GL queries. The caller derives the layout from its own
verified executable.

In snakes-telegram, `scripts/resident-evil-degeneration/reference.py`
performs the build, sandbox setup and input replay. It provides writable
`/work/fixed` and `/work/frames` directories, the Qt runtime resources,
a registered test phone and deterministic clocked audio. The output from
`eka2l1_s3e` includes the following private files.

* `native-gl.tsv` records the swap number, guest microseconds, retired
  instructions, cumulative draws, API counter, reserved zero, cumulative
  GL errors and a frame capture flag.
* `fixed/gl-NNNNN.rgba` holds bottom-up RGBA8 for the first swap in each
  100 ms bucket.
* `frames/audio.wav` contains interleaved signed 16-bit stereo at 48 kHz.

The reference stops at the first swap at or beyond the requested time.
Hash the earlier swaps and exactly the requested duration of audio. Keep
the phone, images, audio, executable and layout local.
