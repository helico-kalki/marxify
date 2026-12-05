# Marxify

A C++/Win32 GUI client for the picture rearranger from `imagemorph.py`.

Every pixel of the source picture travels to the place where a pixel of the
same brightness rank sits in the target picture, so the source picture
rearranges itself into the target picture while keeping its own colors.

## GUI

* **Import source** / **Import target** — the target is scaled to the source size.
* **Drag and drop** — drop a picture onto the left column (upper half = source,
  lower half = target) or anywhere else in the window to fill the first empty
  slot; it replaces the existing picture once both slots are full.
* **Preview** — the default frame, or live playback. **Play** runs the whole
  animation at the configured frame rate; **Pause** stops it, and dragging the
  slider pauses and scrubs manually.
* **Ping-pong loop** — after the rearranged picture, the morph plays backwards
  (without repeating either end picture), so the GIF loops without a jump.
* **Morph frames**, **Hold frames**, **Frame rate (fps)** — animation settings.
  Hold frames are still frames of the untouched source picture at the start and
  of the finished picture at the end of the loop.
* **Export animated GIF** / **Export current frame (PNG)**.

Fonts: Geist (Regular / Medium / SemiBold) is embedded in the executable, so
the app looks the same on any machine; it falls back to Segoe UI if loading
fails.

## Command line

```
Marxify.exe --src quelle.jpg --dst marx.jpg --out morph.gif --frames 30 --hold 10 --fps 12.5 --pingpong
Marxify.exe --src quelle.jpg --dst marx.jpg --out end.png --frame 40
```

| Option | Meaning |
| --- | --- |
| `--frames <n>` | morph interpolation steps (default 30) |
| `--hold <n>` | still frames at start and end (default 8) |
| `--fps <n>` | frame rate (default 12); `--delay <ms>` is accepted too |
| `--pingpong` | append the reversed morph for a seamless loop |
| `--frame <n>` | sequence index for `.png` output (default: last) |

Exit code is 0 on success.

## Build

Needs only MinGW-w64 (g++ and windres, tested with g++ 16.2):

```
./build.sh                     # or: GXX=/path/to/g++ ./build.sh
```

No third-party libraries: GDI+ decodes JPEG/PNG/BMP/TIFF, `gif_writer.h`
contains a small GIF89a encoder with median-cut quantization, `resource.rc`
embeds the fonts. The binary is statically linked, so no runtime DLLs are
needed.

## Files

* `main.cpp` — Win32 GUI (owner-drawn buttons, custom slider), CLI mode.
* `morph.h` — image loading, brightness ranking, frame scheduling, PNG export.
* `gif_writer.h` — palette quantization and the GIF/LZW encoder.
* `resource.rc` + `fonts/` — embedded Geist fonts (SIL Open Font License, see
  `fonts/OFL.txt`).
