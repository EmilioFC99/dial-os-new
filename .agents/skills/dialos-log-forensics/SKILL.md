---
name: dialos-log-forensics
description: >-
  Diagnoses DialOS on-device performance, transition freezes, and boot pacing
  from microSD logs (`dialos.log`, `boot.log`, `crash.log`) on the FiiO Snowsky
  Disc. Use when inspecting hardware test runs or investigating frame drops.
---

# DialOS Hardware Log Forensics

## 1. Read All Three Logs Together
Inspect `/Volumes/MUSIC/.dial-os/boot.log`, the tail sessions of `/Volumes/MUSIC/.dial-os/dialos.log`, and `/Volumes/MUSIC/.dial-os/crash.log` (must be `0` bytes).
- `dialos.log` appends across boots; `boot.log` is overwritten only after Home entry settles. If a boot crashes or powers off early, `boot.log` still reflects the **previous** boot.

## 2. Compute Awake Per-Phase FPS (Ignore Sleep-Diluted Averages)
`boot.log` `home_fps_x10` divides by total wall-clock time including `POWER lock` sleep periods. Always:
1. Check `POWER lock` and `POWER wake` timestamps in `dialos.log` to exclude sleep windows.
2. Compute awake phase FPS from `frames_after - frames_before` divided by `ms_after - ms_before` across phase transition log lines (`PERF` / `BOOT` / `HOME`).

## 3. Spot `> 50 ms` Render Frames via `delta_seconds` Clamp Stretching
Because `app.c` clamps frame `delta_seconds <= 0.05 s`, any frame exceeding `50 ms` slows animation time and stretches wall-clock phase duration proportionally. If a phase runs longer than its nominal `constants.h` duration:
- Check `PERF max_ms` and `slow_frames`.
- Distinguish continuous CPU rasterizer overload (e.g., per-pixel `sqrtf()`/`atan2f()` in `render_draw_arc_aa()`, heavy 3D + background layers) from a single-frame `300–400 ms` stall (synchronous FAT32 `fsync()` on Core 0 at transition Frame 0).
