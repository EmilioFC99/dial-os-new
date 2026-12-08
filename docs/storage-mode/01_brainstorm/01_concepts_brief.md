# DialOS Storage Mode

**Author** Emilio Flores  
**Date** 2026-12-07  
**Status** Brainstorm for concept alignment. Stock binaries and the bundled V2.57 root filesystem were inspected offline. Device tests remain pending.

## Overview

Storage Mode gives a computer temporary, exclusive access to the Disc’s microSD card. A listener can transfer music and a developer can deliver a DialOS build at `.dial-os/mq_ui` without pulling the card. The computer sees the card as a writable drive, including its non-music contents. The entry point is Home → Modes → Storage Mode. DialOS saves the listening position, stops playback, and releases the card before offering writable USB access. It reclaims the card after a verified host release, then either reboots into normal Boot for an accepted new build or refreshes the library and returns Home with the surviving track paused.

Automatic return depends on what the Disc can observe when the computer ejects the card. Automatic update depends on how the device selects the next executable. Both need evidence from the target device before the UI promises either outcome.

## Design decisions at a glance

| Question | Answer |
| --- | --- |
| What does stock do? | FiiO describes entering Storage Mode from Settings, connecting a computer, transferring files, then swiping right to exit and unplugging. The V2.57 player has a path that unmounts the card before exporting it as a writable USB drive and remounts after export stops. |
| What should DialOS adapt? | Use the proven parts of the stock USB and mount sequence, the existing Modes tile, Boot’s library refresh, and the host’s existing `sd-update` command. |
| What should DialOS improve? | Verify each ownership change, preserve the listener’s position, and show the action the user can take. The proposed normal exit is to eject on the computer. Unexpected disconnect enters recovery. Automatic updates require a confirmed clean release. |
| What should DialOS simplify? | Use one Storage Mode screen and one flow for music and build delivery. On a music-only return, reuse the incremental refresh and go directly Home when the catalog is usable. |
| What should DialOS add? | Add an actionable Storage Mode row, live preparation and return status, paused restore with a clear missing-track outcome, and normal Boot after a verified new build is selected. |
| What should DialOS remove? | Replace the display-only Modes row and the passive Now Playing overlay’s `USB CONNECTED`, animated transfer implication, stale free-space estimate, and unconditional `BACK TO HOME` action. |

## Analysis

### Stock V2.57 and current DialOS

| Source | Observed behavior | What DialOS can use |
| --- | --- | --- |
| Stock `mq_player` | Native code syncs and attempts a normal SD unmount, verifies that the SD mount cleared, and refuses entry on failure. It switches the USB role to device and starts the `storage_demo` USB mass-storage gadget backed by the whole `/dev/mmcblk0` device. On exit a native path tears down the gadget before sync and remount. Some configfs writes and cleanup commands lack checks of their results. A separate USB-function branch reaches gadget start without the same inline unmount checks. | Preserve this order. Prefer the player’s existing mode entry and exit if its IPC and remount behavior meet the ownership checks. Confirm the actual mount, gadget backing, and controller state before advancing. |
| Stock `mq_ui` and root filesystem | Stock `mq_ui` references the `usb_storage` screen and artwork. The root filesystem contains a separate `storage_config.sh` example with a writable, removable logical unit and controller bind/unbind, plus the stock launcher that starts `mq_ui` and `mq_player`. Both bundled executables match their root filesystem copies by SHA-256. | The stock screen establishes a reference for the user flow. The native player path identifies the function name used by the binary and the shell example shows a separate configuration. |
| Current DialOS | The Linux probe infers an SD mount from device numbers at two paths and infers storage activity from a nonempty USB Device Controller (UDC) field. USB cable IPC parses a connected bit and currently triggers a re-probe. Modes renders a fixed Storage row. A Now Playing overlay says USB is connected and offers Back to Home, which only closes the overlay. | Turn the Modes row into the entry point and use one live Storage Mode status. Base copy and actions on evidence from the current session. Remove the placeholder return action while the host holds the card. [Linux probe](../../../src/platform_linux.c#L386), [cable IPC](../../../src/protocol.c#L721), [Home input](../../../src/home_screen.c#L368), [Home rendering](../../../src/render_home.c#L1301). |
| Current host deployment and NAND build | `sd-update` checks the target ELF, writes a staging executable, syncs it, atomically moves it to `.dial-os/mq_ui`, and verifies read-back. The NAND build installs an executable at `/usr/bin/mq_ui`, saves the stock executable alongside it, and patches the player’s destructive mount fallback. The location and behavior of the deployed selector for `.dial-os/mq_ui` and the `use_stock` flag are open. | Reuse the existing host deployment workflow. Trace the running executable and the boot selector on the actual test unit before promising an update or using the live build’s executable during card handoff. [Host deployment](../../../tools/dial_os_mac/sd_deploy.py#L90), [NAND build](../../../tools/dial_os_mac/firmware.py#L256). |

The offline references are `vendor/stock_v257/mq_player`, `vendor/stock_v257/mq_ui`, and `vendor/stock_v257/rootfs.squashfs`. In the player, the normal handoff begins at virtual address `0x4e5ddc`, the other gadget entry is at `0x4e5318`, and teardown and remount are visible at `0x4e5f1c` and `0x4e5f3c`. The bundled examples are `usr/project/storage_config.sh` and `usr/project/fiio_init.sh` inside the root filesystem. [DialOS hardware notes](../../../docs/hardware.md).

FiiO’s support guide describes stock use as Settings → Operating Mode → Storage Mode, then connect a USB data cable and transfer files. When the transfer finishes, swipe right on the device to leave Storage Mode, then unplug. Host eject behavior on V2.57 is still open. [FiiO’s Snowsky Disc transfer guide](https://support.fiio.jp/hc/ja/articles/58147168768537-Snowsky-DISC%E3%82%92%E3%83%91%E3%82%BD%E3%82%B3%E3%83%B3%E3%81%AB%E6%8E%A5%E7%B6%9A%E3%81%97%E3%81%A6%E3%83%95%E3%82%A1%E3%82%A4%E3%83%AB%E3%82%92%E8%BB%A2%E9%80%81%E3%81%99%E3%82%8B%E6%96%B9%E6%B3%95%E3%81%AB%E3%81%A4%E3%81%84%E3%81%A6).

### Make card ownership explicit

1. Keep one owner responsible for changing the card between device and host use. On entry, block new playback, scans, artwork jobs, and SD writes. Have the device commit a checked listening snapshot and stop the player. The current playback save ignores database failure. The `a102` stop and `a202` stopped handlers can treat storage preparation as a track ending and restart playback. Storage needs a checked save and an explicit stop. Hold late player status and end-of-track actions from changing the checkpoint or reopening the card. Verify that playback has released its media handles.
2. Drain SD users before export. This includes the scanner, library prefetch, media workers for artwork and lyrics, SQLite, the player, pending playback writes, and SD log or crash writes. Clearing Now Playing artwork today can leave its worker reading from the card. Keep a small snapshot and progress state in RAM. Require a successful ordinary unmount across all mounted partitions. Lazy unmount can hide a busy filesystem while open handles still hold it. On a busy mount, keep ownership with the device and surface the cause. Verify that the backing device and its partitions have no local mounts, and cover remount races with the player. Require that the running UI and any helper or assets needed during transfer can run with the card absent. An executable mapped from the card can keep the filesystem busy.
3. Bind the gadget only after the local release is verified. Verify both the intended backing device and the bound controller. While exported, block new SD work and keep diagnostics in RAM or the existing `/tmp` log. The current logger reports failure even after writing to `/tmp` when the SD path is absent. Use bounded off-card logging and flush once after verified remount to avoid duplicate retries. Publish a read-only status snapshot so the UI can animate and show the action for the current state while card work runs independently.
4. Observe USB link, UDC binding, and logical-unit media state separately. Treat a clean release as proven only after correlating an actual host eject with the device evidence. If the host has released the media, unbind the controller, verify the backing is detached, and remount the same card. A cable drop is a recovery path. For cases the hardware cannot distinguish, use an explicit recovery procedure. Reserve clean-ejection feedback and automatic update for a confirmed release.
5. On a busy unmount, timeout, missing card, or partial gadget failure, keep the card with its current verified owner. Recover through checked cleanup and remount, or offer an actionable retry. Repeating cleanup must be safe after a partial failure. Hold local SD access and update checks while the gadget’s backing or mount state is uncertain. A timeout or repeated tap must never grant storage access to the other side.

Upstream Linux documents that a removable logical unit closes its backing device after a SCSI eject. Check whether V2.57 shows a previously populated `lun.0/file` becoming empty while the USB cable and controller remain connected. Also record filesystem unmount without eject and cable removal alone. [Linux Mass Storage Gadget documentation](https://docs.kernel.org/usb/mass-storage.html).

The ownership check must cover raw block access, mounts, and open files. [App stop and cable dispatch](../../../src/app.c#L1774), [playback stop behavior](../../../src/playback_engine.c#L797), [current mount reaction](../../../src/app.c#L1520), [scanner cancellation](../../../src/library_scanner.c#L1855), [Now Playing artwork](../../../src/now_playing_media.c#L737), [logging](../../../src/platform_linux.c#L606).

### Return with a current library and a paused track

Reuse the Boot worker’s library-open, incremental scan, catalog reconciliation, and bounded cover precache. The existing Home remount opens the database synchronously before starting the worker. Start storage refresh through the worker-owned path. Keep heavy I/O, worker joins, database commits, and update checks off Core 0. Retain a small in-memory summary while refreshing, publish usable results together, and keep library controls gated while their data is stale. Use the existing verified FAT32 timestamp and SQLite rules. Return Home when the catalog is usable and listening state is reconciled. Unfinished cover warming can continue in the background if it is safe for normal navigation.

Save stable track identity, queue context, and elapsed position. Resolve them against the refreshed catalog. The scanner already has move matching. It can retain a track ID when a recording is replaced at the same path, so verify the interrupted recording itself using the existing audio fingerprint where a move or replacement leaves doubt. A changed or ambiguous match follows the unavailable path. Use the existing playback persistence to restore the surviving recording paused. Clamp the saved position to the refreshed duration and defer load and seek to manual Play. If the track was deleted, replaced, unreadable, or cannot be identified safely, return with Now Playing idle and show “Previous track unavailable.” An idle session returns idle. The same restore policy applies after an update reboot. Keep remaining valid queue entries where applicable. The next action stays with the listener. If the host removes the card or replaces it with a different one, avoid applying the old card’s state. [Boot scanner worker](../../../src/library_scanner.c#L1504), [move matching](../../../src/library_scanner.c#L1451), [mount refresh and scan completion](../../../src/app.c#L1441), [paused restore](../../../src/playback_engine.c#L176), [hardware and SD rules](../../../AGENTS.md).

### Validate a changed build after reclaiming the card

A candidate must be a complete, compatible build that differs from a trustworthy baseline. FAT32 modification time and file size cannot establish byte identity. Capture the pre-export identity of the SD candidate, distinguish it from the running build identity, and confirm the selector will load the accepted candidate. Reuse the host deployment’s atomic final name and read-back digest. Determine what durable completion marker or manifest the device needs if the existing contract cannot distinguish a complete deployment from a partially copied ELF. Decide whether any host given write access may deliver a runnable build or whether automatic updates require an explicit developer deployment. A host-supplied digest checks copy integrity. Trust in the build source is a separate decision. The boot selector must reject an invalid candidate on a later ordinary Boot as well. Bound boot attempts and define a fallback for a candidate that fails to reach a healthy Boot. Preserve `use_stock` once its actual device behavior is verified.

Check candidates off the UI thread and after exclusive local ownership returns. Apply automatic reboot only on a clean release and an accepted new candidate. Set the expectation before host transfer that an accepted build will restart the Disc. Show “Restarting to update” once the decision is made, and show update success only after normal Boot loads the expected identity. Use the normal reboot and Boot flow, which will refresh the library. Unchanged, absent, or invalid candidates take the library refresh path. An invalid candidate warrants a clear message without interrupting library use. If the boot path or interrupted-copy behavior cannot be verified yet, music transfer can still be evaluated on its own while update activation remains an open requirement. [ELF verification](../../../tools/dial_os_mac/elf.py#L21), [atomic host deployment](../../../tools/dial_os_mac/sd_deploy.py#L90), [current shutdown path](../../../src/platform_linux.c#L514).

### Resolve the trade-offs

- **Separate the display from card operations.** A worker waits for the player, drains SD jobs, and changes ownership. The display keeps rendering from a read-only RAM snapshot. The extra work is a small set of state acknowledgments, and entry can take as long as a real drain needs.
- **Reconcile against hardware after an interruption.** Recheck mount, gadget backing, and controller state before any retry or after a player or UI restart. This prevents a lost screen or stale event from silently changing ownership. The trade-off is a visible recovery wait and host-specific verification.
- **Establish what was present before export.** Save the listening checkpoint and the candidate’s content identity while the device has the card. Checking one recording and one candidate after return avoids a full-library content comparison. The cost is bounded work before handoff and after reclaiming the card.

The intended result is one transfer flow, a current library on return, a paused listening position the user can resume, and a reboot when a verified build calls for it.

### Keep the interface tied to measured progress

Use the current Boot and Home choreography as benchmarks. The proposed Modes row explains that entry stops playback and that a supported build can trigger a restart. It opens one Storage Mode screen that changes its message as the underlying work progresses.

| State | Proposed display and action |
| --- | --- |
| Preparing | “Preparing storage” with the current step, such as saving playback or releasing the card. Back can cancel before handoff. A local release failure offers Retry or Back once local ownership is settled. |
| No data connection | “Connect a USB data cable.” A charge-only connection continues to prompt for a data cable while enumeration is absent. |
| Host has access | “Eject on your computer,” with an indeterminate indicator. Transfer counts and free space require live evidence. |
| Release or interruption | “Reconnecting storage” on a confirmed release. Show “USB disconnected” after an unexpected cable drop and surface the action that the verified recovery state allows. |
| Refresh or update | “Refreshing library” with real scan progress when available, or “Restarting to update” for an accepted candidate. A remount failure shows an actionable retry. |
| Home | Return with the old recording paused and Play available. If it is unavailable, show idle Now Playing and a brief explanation. |

Preserve screen lock and wake if they can operate independently of card ownership. Define what long-press Power does while exported. Back and cancellation must respect the same ownership checks as a normal transition. [Current Storage presentation](../../../src/render_home.c#L1301), [Modes placeholder](../../../docs/north_star.md#L421), [frame-budget and progress rules](../../../AGENTS.md).

## Goals and non-goals

- In scope are writable USB transfer over the Disc’s USB data port, exclusive card ownership, responsive status, a safe return after host release, incremental refresh, and paused restore or a clear unavailable-track outcome.
- Update detection and reboot are part of the intended experience. The actual boot selector, release evidence, and full-copy validation determine when that branch can be enabled.
- Out of scope are USB DAC or Bluetooth mode changes, a new file-transfer protocol, a generic backup or firmware installer, and device-driven repair, formatting, or deletion of user media. Running DialOS never changes user media as part of transfer or recovery.

## Alternatives weighed

| Option | Assessment |
| --- | --- |
| Leave card removal as the only transfer workflow | It stays available and avoids coordination with the gadget. It leaves the frequent transfer path and update delivery inconvenience unresolved. |
| Reuse the stock player’s mode path behind the DialOS UI | Preferred if its commands, release evidence, and remount behavior can be verified. It preserves the existing hardware contract and limits new control code. |
| Own configfs directly from DialOS | Consider if stock IPC has no safe way to stage and verify transfer. This requires a single owner across USB modes, verified host/device role control, and proof that the stock player cannot remount outside the agreed sequence. |
| Use device Back or cable loss as host release | Discard as a clean-release policy. Both can interrupt outstanding host writes. They can lead to recovery when the hardware state is verified. |
| Reboot after every transfer | Avoid for music transfer. It adds a full boot even when only the catalog changed. Reserve normal reboot for a verified update and keep the non-update refresh path in-process. |
| Build a custom transfer protocol or reindex the entire catalog | The existing gadget and incremental scan address the normal case with less code, I/O, and waiting. Rebuild remains a recovery option if a missing or invalid database requires the existing rebuild path. |

## Key decisions and staging for next steps

1. Trace stock control IPC, exact USB role/UDC/LUN changes, mount ownership, and executable provenance on V2.57 before specifying platform behavior. Capture the sequence for clean OS eject while still connected, eject then disconnect, unplug without eject, charge-only cable, an active transfer, and a mount/remount failure on the intended desktop hosts, starting with the existing macOS deployment workflow. Observe which paths the player can initiate on its own.
2. Set the recovery and update policies from this evidence. Rehearse failures with a spare card. Cover busy unmount and open processes, duplicate input and replug, removal during scan, shutdown or player restart during export, changed/invalid/partial/unchanged build, and failed boot selection. Verify local and host ownership never overlap, and check user media bytes and FAT32 timestamps against the fixture before and after a no-op round trip.
3. Prove the music round trip first, then paused restore and the update branch. Cover ordinary, boundary, and recovery cases with failing tests before production C changes. Use the app’s fake platform to verify ordering, worker readiness, error propagation, gating and paused restore, then validate the full flow with wired audio on the Disc. Record a phase timeline with a session identifier, hardware observations, ownership, failures, refresh outcomes and `PERF` metrics (`avg_ms <= 14`, `slow_frames == 0`). Include awake, lock/wake, and slow-card observations.
4. After concept alignment, make the interactive HTML overview and full-bleed 360×360 studio from the repository’s Boot and Home references. Include Dark/Light, foreground ghost/hide, wheel and keyboard controls, and a loopable transition scrubber. Show the verified state changes, proposed failure copy, and the missing-track outcome. Get the user’s UI approval before implementation planning or C edits.

## Goldfish review record

Each reviewer ran in a fresh conversation using GPT-6.2 Sol with high reasoning effort. The reviewers inspected repository evidence without making device changes.

| Lens | Status | Contribution |
| --- | --- | --- |
| Design critic | Completed | Stock handoff, destructive race boundaries, update constraints |
| Codebase details | Completed | Native call paths, stop and worker behavior, off-card logging |
| Zoom-out | Completed | Single-purpose scope, audio identity, verified boot selection |
| Comprehension | Completed | Actionable status and safe exit, clear listening and update outcomes |
| Implementation readiness | Completed | Ownership evidence, rollback, fixture and frame testing |
| Structural | Completed | Shared refresh boundary and one ownership authority |
| Inventive catalyst | Completed | Responsive ownership handoff, recovery checks, pre-export identity |
