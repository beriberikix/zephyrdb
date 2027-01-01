# ZephyrDB Tests

All suites are standalone Zephyr test applications discovered by Twister
via their `testcase.yaml`. Each app pulls in ZephyrDB as a Zephyr module
(`EXTRA_ZEPHYR_MODULES` pointing at the repo root), so tests build through
the real Kconfig — no source-inclusion or fake `CONFIG_*` definitions.

## Suites

| Suite | Testcase ID | Backend | Covers |
|---|---|---|---|
| `unit/kv_zms` | `zephyrdb.unit.kv.zms` | ZMS on `storage_partition` (flash simulator) | KV set/get/delete round-trips, overwrite, zero-length values, size limits, namespace isolation, iterators, index persistence across re-init (namespace separation, deletes, overwrites), string helpers (round-trip, empty, truncation termination, unterminated blobs) |
| `unit/kv_nvs` | `zephyrdb.unit.kv.nvs` | NVS on `storage_partition` | Same suite source as `kv_zms`, plus the deterministic 16-bit record-ID collision test |
| `unit/kv_defaults` | `zephyrdb.unit.kv.defaults` | ZMS | Defaults table: first-boot seeding, modified values surviving re-init, new entries added on upgrade, deleted keys re-seeded, standalone apply, invalid-entry reporting; namespace reset (defaults restored, other namespaces untouched, empty namespace, keys from a previous boot) |
| `unit/kv_events` | `zephyrdb.unit.kv.events` | ZMS | Event listener dispatch: success statuses, multi-listener, null-notify slots, no event when an operation is rejected before validation (operations that fail later *do* emit, carrying the failure status) |
| `unit/ts_basic` | `zephyrdb.unit.ts_basic` | LittleFS (`boards/native_sim.overlay`) | Append (single + batch API), flush sync, aggregates with exact values, time windows, cursors (file + unflushed RAM), recovery truncation, stats, cursor reset rewind, descending traversal (reverse order, unflushed samples, windows, empty stream), consumed watermark (round-trip, persistence across re-init, corruption reads as unset, resumed drain) |
| `unit/ts_agg` | `zephyrdb.unit.ts_agg` | LittleFS | Aggregate queries with `CONFIG_ZDB_TS_MAX_AGG_POINTS=8`: uncapped COUNT (fast path and windowed scan), unflushed samples counted, empty-window semantics per aggregate, truncation reporting |
| `unit/ts_multistream` | `zephyrdb.unit.ts_multistream` | LittleFS | Four concurrent streams: interleaved appends stay separate, one flush covers every stream, slot exhaustion reports BUSY, close releases and flushes, shared handles, independent cursors, per-stream watermarks |
| `unit/ts_rollover` | `zephyrdb.unit.ts_rollover` | LittleFS | Bounded streams with 10-record segments: stays bounded and keeps the newest samples, cursors span segments in both directions, COUNT agrees with a walk, segment window survives restart, single-file streams adopted, watermark outlives discarded data |
| `unit/ts_delta` | `zephyrdb.unit.ts_delta` | LittleFS | Compact 16-byte records: timestamp/value round-trip, smaller on storage, COUNT agrees with a walk, reverse traversal, unflushed decode, restart, and re-basing when a timestamp outruns its segment |
| `unit/doc_basic` | `zephyrdb.unit.doc_basic` | LittleFS | Field CRUD for all implemented types, save/open persistence, delete, query filters (count-only, materialized, AND, limit), path-traversal rejection, header- and payload-CRC corruption, truncated files, staged-save recovery, v1 format compatibility, FlatBuffers export (round-trip, size query, short buffer) when built with flatcc |
| `unit/shell` | `zephyrdb.unit.shell` | ZMS + LittleFS | The `zdb` command tree over the dummy shell backend: every leaf reachable, status-to-errno mapping, unregistered instance, KV encodings and round-trips with no truncation at the slab bound, TS walk/aggregate/watermark and stream release under a single-stream build, document typed set/get, query result release, and save persistence across re-init |
| `unit/shell_fcb` | `zephyrdb.unit.shell_fcb` | FCB on `storage_partition` | The `zdb ts` commands on the FCB backend: append and read to the end of the log, flush as a no-op, and unsupported commands reported as such |
| `integration/workflows` | `zephyrdb.integration.workflows` | ZMS + LittleFS | KV/TS/DOC on one instance, single-stream semantics, independent cursors, health, stats export/validate |
| `samples/verify` | `zephyrdb.samples.verify` | ZMS + LittleFS | The critical path of each sample (kv_basic, ts_basic, doc_basic) |
| `upgrade/storage` | `zephyrdb.upgrade.storage.zms`, `.nvs`, `.fcb` | ZMS or NVS, LittleFS or FCB | Stored data stays readable and writable across Zephyr releases: KV after garbage collection, deletes and the key index; time-series samples and watermark (standard records, compact records in bounded streams, and FCB, which has no watermark); documents of every field type. See [Storage upgrades](#storage-upgrades) |
| `hardware/persistence_nrf52840dk` | `zephyrdb.hardware.persistence` | NVS + LittleFS on real flash | KV close/reopen persistence, TS append-log growth, recovery, multi-field DOC persistence. `build_only` in CI. |

`unit/kv_common/` holds the KV suite source shared by the ZMS and NVS apps.

Backend fixtures:

- **ZMS/NVS**: mounted on `storage_partition` (native_sim flash simulator),
  mirroring `samples/shell_basic`.
- **LittleFS**: `boards/native_sim.overlay` adds a 256 KB partition at
  0x100000 with a `zephyr,fstab,littlefs` automount at `/lfs`.
- On nrf52840dk the hardware suite reuses the (MCUboot-less) `slot1_partition`
  for LittleFS and `storage_partition` for NVS.

## Storage upgrades

`upgrade/storage` writes a known data set, checks it, keeps using it, and checks
it again. Twister runs those steps in one image, which covers
reopening the database on the same Zephyr release. `upgrade/run_pairs.py` splits them across two images: the
older Zephyr release writes the simulated flash and the newer one does the rest.
CI runs it for every pair of supported releases in the run.

To run it locally, build the suite with Twister under each release and copy the
images to `<images>/<version>/<variant>/zephyr.exe`, for example
`images/v4.4.3/zephyrdb.upgrade.storage.zms/zephyr.exe`. Then:

```bash
python3 tests/upgrade/run_pairs.py images
```

## Running locally

From a west workspace with a
[supported Zephyr release](../docs/compatibility.md) (this repo's `west.yml`
pins the default) and the matching Zephyr SDK installed:

```bash
# Everything CI runs on native_sim:
python3 $ZEPHYR_BASE/scripts/twister -T tests -p native_sim -v --inline-logs
python3 $ZEPHYR_BASE/scripts/twister -T samples -p native_sim -v --inline-logs

# One suite:
python3 $ZEPHYR_BASE/scripts/twister -T tests/unit -p native_sim \
        -s zephyrdb.unit.kv.nvs -v --inline-logs

# Hardware build gate:
python3 $ZEPHYR_BASE/scripts/twister -T tests/hardware -p nrf52840dk/nrf52840 \
        -v --inline-logs

# Execute the hardware suite on a connected board:
python3 $ZEPHYR_BASE/scripts/twister -T tests/hardware -p nrf52840dk/nrf52840 \
        --device-testing --device-serial /dev/ttyACM0
```

Note: native_sim only builds on Linux. On macOS/Windows use a Linux
container or VM for the native_sim suites; the hardware suite cross-compiles
anywhere the Zephyr SDK runs. On a 64-bit-only host toolchain (for example an
arm64 VM) build `native_sim/native/64` and add `-K`, since the suites list
`native_sim` in `platform_allow`.

Zephyr matches `boards/<board-target>.overlay`, and `native_sim.overlay` only
matches an unqualified target — so `native_sim/native/64` would not find it,
leaving the LittleFS partition absent and `/lfs` unmounted. Every suite that
needs a filesystem therefore ships a `boards/native_sim_native_64.overlay`
alongside it, a one-line `#include` of the shared overlay. Add one to any new
suite that carries a `native_sim.overlay`, or it will pass on CI and fail on a
64-bit-only host.

Several suites build with non-default Kconfig values so a bound is reachable
in a test — the aggregate cap, stream slots, and segment sizes, among others.
Their `prj.conf` says which and why.

## FlatBuffers export

The export tests are guarded by `CONFIG_ZDB_FLATBUFFERS`, which is off by
default. CI runs them in a second pass with the flatcc-zephyr release pinned in
`west.yml`. To run them from a workspace that has the module:

```bash
python3 $ZEPHYR_BASE/scripts/twister -T tests/unit/doc_basic -T tests/unit/ts_basic \
        -p native_sim --extra-args=CONFIG_FLATCC=y \
        --extra-args=CONFIG_ZDB_FLATBUFFERS=y
```

## Known coverage gaps

- The FCB TS backend has no dedicated unit suite (aggregation and recovery are
  LittleFS-only features). `unit/shell_fcb` and `upgrade/storage` cover appending,
  reading, and discarding the oldest sector.
- Reboot persistence is approximated with `zdb_deinit()`/`zdb_init()` cycles
  against a backend that stays mounted; a real power cycle is only exercised by
  the hardware suite. Concurrent multi-thread access is not simulated.
