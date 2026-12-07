# Boot crash investigation

Identify the active boot operation and SQL statement at the repeatable fault. Preserve the existing brightness policy. The three device attempts on revision d0156cfa92b5 reached the same SQLite program counter. The original SQL, thread and cause remain unknown.

- [x] Verify the [saved crash report](/private/tmp/dialos-boot-crash-sruu0f3_/crash.log), session log and catalog are available. Record the catalog SHA-256 and use a fresh disposable copy and isolated music root for each replay. Keep catalog contents out of Git.
- [x] Use the [host app harness](../../../tests/c/test_app.c) and [host SQLite build](../../../Makefile) to drive the actual boot configuration and mounted-card path in [begin_library_mount_sync()](../../../src/app.c). Use volume 0, maximum 120 and brightness 10 as proxies from the earlier successful revision. The failing attempts have no surviving aa24 values. Record the playback readiness gates actually satisfied. Exercise catalog open, view refresh, playback readiness, scanner startup and the count read that can overlap the worker. Record which stages actually run. Wait for the worker before closing the database. Capture sanitizer output and a debugger backtrace on failure.
- [x] Compare the saved catalog with a freshly initialized catalog using the same harness. Repeat the warm-catalog case from a fresh copy and record attempt counts, crash sites and the last completed operation. An isolated music root cannot reproduce the card’s media traversal. Report that limit and any host/target differences.
- [ ] If the host reproduces the crash, identify the caller, SQL statement and failing condition. Reduce it to a failing regression test using synthetic catalog rows where possible. Report evidence before selecting a production fix.
- [x] If the host replay is inconclusive, first add a failing crash-record test. Instrument operations reachable on the Disc during the failing boot phase, recording host coverage separately, including query preparation in [catalog access](../../../src/library_db.c) and relevant [scanner work](../../../src/library_scanner.c). Set a stable operation and query identifier before entering SQLite and clear or restore it on return. Map identifiers to statements or explicitly named multi-statement batches. If only a batch can be identified, report its individual statement as unresolved. Cover database initialization as well as later SELECTs. Keep concurrent callers distinguishable so one thread cannot overwrite the faulting thread’s evidence.
- [x] Extend the [fatal signal handler](../../../src/platform_linux.c) and [existing crash record formatter](../../../src/app.c) only as needed to carry those identifiers. Use pre-established signal-safe state. Test active, unknown, completed and overlapping operations, bounded formatting, and preservation of the existing signal, address, uptime, state and count fields. Avoid allocation, locks, SQLite calls and normal logger flushes in the handler.
- [x] On the diagnostic-build path, run make test, commit the instrumented source, run make mq-ui and ./dial-os-mac build in the sibling worktree, then deploy with ./dial-os-mac sd-update --volume /Volumes/MUSIC and verify the SHA-256 read-back.
- [ ] **[⚠️ UNVERIFIED] Deferred V2.57 hardware test.** Cold boot the diagnostic build once. After shutdown, inspect the matching session revision and any new crash record. Match its operation, query identifier and addresses to that executable. If Home is reached, report the successful attempt separately. Resume the brightness investigation once boot is stable.

## Replay and build results

The saved catalog SHA-256 was 30e292b204757706f2d90667fccdb36c3b5e14e197a589803865400c1734ebab before and after testing. Three independent copies reached catalog open, view refresh, count reads, playback restoration and scanner completion using immediate player configuration. Each opened with 1,465 tracks and 273 albums. Reconciliation against the empty test music root removed those rows from each disposable copy. Two fresh-catalog runs exercised immediate and delayed player configuration. In the delayed case playback restoration waited until the eighth send succeeded. All five host attempts completed without a matching crash. Actual failing-session inputs, player timing, MIPS behavior and real card traversal remain unverified. The regression-test branch for a reproduced fault was therefore inapplicable.

Revision ac70494a92f9 passed 23 tooling tests and 36,853 C assertions. A signal delivered inside SQLite on the host captured operation 1143 and query 98648 during the tracks count. The MIPS executable and V2.57 firmware image built. The deployed executable on MUSIC matched SHA-256 14a9db2dde456d2d9835a687ecdea90a84eb62949720275ac78e4488a7212cae.

For the hardware result, read operation_id as a line in src/library_db.c at the deployed source revision and query_id as the low 19 bits of the SQL-template FNV-1a hash (zero hash remapped to one). Use both to narrow attribution; report ambiguity if multiple candidates match. Zero operation and query indicate no active marker. thread_id is the Linux thread ID. A batch identifier only identifies the batch. A matching fault and a root cause still require device evidence.

Review baseline is 98ba65b345043ba3c29adec3ce1c5e51b8a15482. This checklist and the local vendor input symlink were untracked.

---

### 🔍 Assumption Lifecycle Legend

- [⚠️ UNVERIFIED] Direct evidence is still needed.
- [⏳ ACK] The user has accepted an unresolved assumption and scheduled an empirical test.
