# Boot backlight investigation

Determine when the backlight setting changes between takeover, dim Home and the first visibly brighter Home after unlock. Preserve the existing brightness policy and LCD sequencing during measurement.

- [x] In [tests/c/test_app.c](/Users/emilio.flores/repos/dial-os-new-boot-backlight-trace/tests/c/test_app.c:402), first reproduce the missing diagnostic evidence with a failing trace assertion. Exercise normal boot through lock and wake, valid endpoint readings of 0 and 255, and unavailable readings. Verify event order, that unavailable is distinguishable from zero, and that the requested brightness and final Home state are preserved.
- [x] In [src/platform.h](/Users/emilio.flores/repos/dial-os-new-boot-backlight-trace/src/platform.h:43), expose a read-only backlight sample to the application with explicit availability. Keep the requested level and kernel-reported level distinct.
- [x] In [src/platform_linux.c](/Users/emilio.flores/repos/dial-os-new-boot-backlight-trace/src/platform_linux.c:118), read the configured brightness attribute and, if exposed, the driver's actual_brightness attribute. Report missing, malformed or out-of-range readings as unavailable independently. Reuse existing bounded reads and record levels in raw PWM units.
- [x] In [src/app.c](/Users/emilio.flores/repos/dial-os-new-boot-backlight-trace/src/app.c:1173), timestamp samples around takeover and application of the decoded aa24 level, at playback restoration and boot phase changes, on settled Home, and around the first lock and wake. Sample immediately before sleep, after sleep, before and after LCD wake, after brightness restoration, and once Home settles again. Buffer events with the existing logger. Keep reads sparse and disk flushes off active transitions.
- [ ] Run `make test` and `./dial-os-mac build` inside the sibling worktree. Check the deployed revision against the trace header before interpreting results.
- [ ] **Deferred hardware test.** Deploy with `./dial-os-mac sd-update --volume /Volumes/MUSIC`. Cold boot the V2.57 Disc, observe both dim points, wait for settled Home, lock once, unlock once, then shut down normally. Record the display with fixed camera exposure if available to correlate apparent brightness with boot labels and compare the same Home screen before and after wake. Inspect that session’s trace and frame timings after remounting the card.
- [ ] **[⚠️ UNVERIFIED]** Determine whether the second visible dim and brighter Home correspond to a change in the configured level, driver-reported level, or only an observed change in light output between samples. A sysfs reading alone cannot establish panel luminance or identify a second writer. Report any unresolved cause before proposing a brightness change.

- [x] Trace Home and Locked aa24 events through first settled wake. Test that a locked update is applied only on wake.
- [x] Capture a fresh monotonic timestamp per sample, the requested setting and separate availability for configured and driver-reported brightness.
- [x] Add host coverage of the production attribute reader, including independent missing attributes, malformed, truncated, 0, 255 and 256. Wire the portable reader and tests into the Makefile and test runner as needed, and add runtime state and path constants in their existing headers as needed.

- [x] Sample the first successfully presented Home frame after boot and retain the settled sample.
- [x] Gate presentation markers and the wake cutoff on successful framebuffer presentation. Propagate the presentation outcome through src/platform.h and src/platform_linux.c. Test acquisition failure, failed presentation and successful retry with the fake platform in tests/c/test_app.c.

Verification: 23 tooling tests and 36,827 C assertions passed. Both target builds succeeded. SD deployment of d0156cfa92b5 to MUSIC passed SHA-256 read-back. The on-device session header, phase timings, and brightness observations await a cold boot and lock/wake cycle.

Review baseline: d43eff9c50db0e3567b154f2b094951f99142e8e. Only this checklist was untracked in the sibling worktree before implementation.

---

### 🔍 Assumption Lifecycle Legend

- [⚠️ UNVERIFIED] An external contract or observation requires direct evidence.
- [⏳ ACK] Evidence is unavailable, the risk has been accepted, and an empirical test is scheduled.
