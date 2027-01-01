# Changelog

Notable changes per release. ZephyrDB is 0.x: the API may change between minor
releases. On-disk formats are versioned and readers accept older ones.

## Unreleased

### Fixed

- The FCB setup of the `ts_basic` sample (`prj_fcb.conf`) works on the nRF52840
  DK. It pointed at the bootloader partition, so opening the stream failed with
  `ZDB_ERR_NOMEM` before anything was written. It now uses `storage_partition`
  and reads its samples back.
- The `ts_basic` sample prints the average as a number. It printed `avg=%f`
  because floating-point formatting was not enabled.
- The `ts_basic` sample no longer overflows its main stack on Arm boards when it
  stores to LittleFS.

## v0.8.1

Maintenance release. No API or on-disk format changes. Requires Zephyr v4.4.0 or
newer; v4.4.3 or v4.5.1 recommended.

### Added

- Storage upgrade tests: CI writes data under each supported Zephyr release and
  uses it under every newer one.

### Changed

- flatcc-zephyr is pinned to its
  [v0.1.0](https://github.com/beriberikix/flatcc-zephyr/releases/tag/v0.1.0)
  release, which moves FlatCC to v0.6.4.
- The FlatBuffers export tests and samples are now tested on every supported
  Zephyr release.

### Fixed

- Reading an FCB time-series stream to its end finishes with
  `ZDB_ERR_NOT_FOUND`, as on LittleFS. It used to report
  `ZDB_ERR_UNSUPPORTED`, so every complete read of an FCB stream looked like a
  failure, including `zdb ts read`. The FCB test suite now runs in CI instead of
  only being built.

## v0.8.0

Support for multiple Zephyr releases. No API or on-disk format changes. Requires
Zephyr v4.4.0 or newer; v4.4.3 or v4.5.1 recommended.

### Added

- Support for every stable Zephyr release from v4.4.0 on: v4.4.0 to v4.4.3,
  v4.5.0 and v4.5.1. Support follows Zephyr's own support window, including
  LTS; see `docs/compatibility.md`.
- A build warning when the ZMS key-value backend is used on Zephyr older than
  v4.4.3, where mounting ZMS can corrupt stored data.

## v0.7.1

Maintenance release. No API or on-disk format changes. Requires Zephyr v4.4.3.

### Changed

- Zephyr is pinned to v4.4.3 (was v4.4.1). It fixes a ZMS mount error that
  could corrupt stored data, which affects the ZMS key-value backend, and a
  file handle leak when truncating a file on open fails.

## v0.7.0 — events-focused refresh

Eventing grew from key-value only to cover every model, but the documentation
and the tests did not follow. This release makes what ZephyrDB reports match
what it does, puts the whole surface under CI, and reports the state changes
recent features had been making silently.

### Added

- **Instance events.** A fourth listener category, `zdb_core_event_listener_t`
  / `zdb_core_event_t`, registered through `zdb_cfg_t.core_event_listeners`.
  Reports `ZDB_CORE_EVENT_INIT`, `ZDB_CORE_EVENT_DEINIT` and
  `ZDB_CORE_EVENT_HEALTH`, the last carrying `prev_health` and `health`.
  Health was previously observable only by polling `zdb_health()`.
- `ZDB_TS_EVENT_ROLLOVER` — a bounded stream discarding its oldest segments,
  with the bytes dropped in `truncated_bytes`. This is the only place ZephyrDB
  destroys data on purpose, and it used to do so silently.
- `ZDB_TS_EVENT_WATERMARK` — a consumed watermark set or cleared, reporting the
  position in `sample_ts_ms`.
- `ZDB_EVENT_KV_INDEX_FULL` — a key that stored successfully but did not fit
  `CONFIG_ZDB_KV_INDEX_MAX_ENTRIES`. The value stays readable by name; only
  enumeration is lost. Previously silent.
- `zdb_core_event_chan` and `zdb_eventing_zbus_publish_core()`.
- Test suites `unit/core_events`, `unit/doc_events` and `unit/eventing_zbus` —
  the zbus adapter had no automated coverage of any kind before this.

### Fixed

- **Health could never degrade with `CONFIG_ZDB_STATS=n`.** `zdb_health_check()`
  decided from the durability counters, which compile away when statistics are
  off, so such builds reported `ZDB_HEALTH_OK` no matter how much corruption
  they met. Degradation is now tracked independently of the counters.
- **Document events never reported failures.** `zdb_doc_save()`,
  `zdb_doc_delete()` and `zdb_doc_create()` passed a hardcoded `ZDB_OK` and
  returned before the emit on every error path, so a listener could not tell a
  failed save from one that never happened. They now carry the real status.
- **Time-series recovery never reported failures.** Ten early returns in
  `zdb_ts_recover_stream()` emitted nothing; all now report through one exit.
- **Flush events undercounted.** Only the periodic work-queue drain emitted, so
  flushes caused by `zdb_ts_close()` or by a full ingest buffer during append
  were invisible and `flushed_bytes` did not reflect what reached storage.
  Every flush path now reports.
- **`zdb_deinit()` could crash after an append.** The time-series context was
  freed without settling a queued flush, leaving the work queue to run a
  handler in memory that had since been reused. It is now cancelled first.
- `samples/eventing_zbus` had no `sample.yaml`, so Twister never built it —
  the reason this drift went unnoticed. It now builds in CI, mounts LittleFS so
  its time-series and document paths actually run, and fails rather than
  silently skipping them.

### Changed

- `CONFIG_ZDB_EVENTING` now depends on `ZDB_CORE` rather than requiring a data
  model, since instance events are model-independent.
- Event callbacks are documented as never running while an internal lock is
  held, so a listener may call back into the same instance. Flush, rollover and
  health events detected inside locked sections are published on release.
- Health is documented as one-way and derived from time-series integrity
  checks; nothing restores an instance to `ZDB_HEALTH_OK`.
- README, `docs/api.md` and `docs/configuration.md` rewritten around the four
  categories. The README described eventing as key-value only, and is also the
  Doxygen mainpage, so that text was the published API site's definition.

## v0.6.0

Operator-complete `zdb` shell command tree. See the GitHub release notes.

## v0.5.0

First tagged release. Requires Zephyr v4.4.1.
