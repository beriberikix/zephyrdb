# Zephyr Compatibility

One ZephyrDB release supports several Zephyr releases. You can choose the
Zephyr version that suits your product and update ZephyrDB independently.

## Supported releases

| Zephyr series | Supported releases | Recommended | Zephyr end of life |
|---|---|---|---|
| 4.5 | v4.5.0, v4.5.1 | v4.5.1 | 2027-10-28 |
| 4.4 | v4.4.0, v4.4.1, v4.4.2, v4.4.3 | v4.4.3 | 2027-04-12 |

Use the latest patch release of your series: it carries Zephyr's own bug and
security fixes. Zephyr 4.5 needs CMake 3.28 or newer.

### ZMS on Zephyr v4.4.0 to v4.4.2

These releases have a
[Zephyr bug](https://github.com/zephyrproject-rtos/zephyr/issues/119632) that
can corrupt a ZMS partition when it is mounted. With
`CONFIG_ZDB_KV_BACKEND_ZMS=y`, use Zephyr v4.4.3 or newer; on the older
releases, use the NVS backend. ZephyrDB prints a build warning for the affected
combination.

## Support policy

ZephyrDB follows
[Zephyr's support window](https://docs.zephyrproject.org/latest/releases/index.html),
starting with Zephyr 4.4.

- **What is supported:** every stable Zephyr release from v4.4.0 on, including
  patch releases, for as long as Zephyr supports its series. Release candidates
  and Zephyr `main` are not supported.
- **LTS releases:** a Zephyr LTS series from 4.4 on is supported for its full
  LTS period. Zephyr 3.7 LTS predates the 4.4 baseline and is not supported.
- **When support is added:** a new Zephyr release is supported once it passes
  the ZephyrDB test suites and is listed in the table above.
- **When support ends:** on Zephyr's end-of-life date for the series. The next
  ZephyrDB minor release removes it from the table and the test list, and the
  [changelog](https://github.com/beriberikix/zephyrdb/blob/main/CHANGELOG.md)
  announces it. Earlier ZephyrDB releases keep working with it.
- **Version-specific features:** a feature that needs a newer Zephyr release
  documents that requirement. Everything else works on all supported releases.

## Choosing a Zephyr version

The Zephyr revision in ZephyrDB's `west.yml` is the default for developing
ZephyrDB itself, not a requirement. Set the version you want in your
application's own manifest:

```yaml
manifest:
  projects:
    - name: zephyr
      url: https://github.com/zephyrproject-rtos/zephyr
      revision: v4.5.1
      import: true
    - name: zephyrdb
      url: https://github.com/beriberikix/zephyrdb
      path: modules/lib/zephyrdb
      revision: v0.8.1
```

### Upgrading devices with stored data

Data written under one supported Zephyr release can be read and updated under a
newer one. CI checks this on simulated flash for key-value data on ZMS and NVS,
time-series data on LittleFS and FCB, and documents on LittleFS. Moving to an
older Zephyr release is not covered.

If you store time-series data on FCB, check `CONFIG_ZDB_TS_FCB_FLASH_AREA_ID`
when you change Zephyr releases. The ID of a partition can change, and the old
number may then select a different partition. See the
[configuration reference](configuration.md) for a build-time check.

Before upgrading devices in the field, test on your hardware with a copy of real
data.

## How releases are tested

Each version runs the test suites and samples on `native_sim` and builds the
hardware suite for the nRF52840 DK. The `native_sim` run includes the
FlatBuffers export tests and samples, built with the
[flatcc-zephyr](https://github.com/beriberikix/flatcc-zephyr) release pinned in
`west.yml`. Storage written under each supported release in the run is then used
under every newer one.

| When | Zephyr versions |
|---|---|
| Pull requests and pushes to `main` | Latest patch of each supported series |
| Release pull requests (`release/*` branches) | Every supported release |
| Weekly, and manual runs | Every supported release, plus Zephyr `main` |

Failures on Zephyr `main` do not fail the run; they give early notice of
upcoming changes. Weekly runs, and manual runs on ZephyrDB's `main` branch,
report them in a GitHub issue titled *ZephyrDB CI fails on Zephyr main*, adding
a comment if that issue is already open.

## Maintaining the version list

The versions under test live in `.github/zephyr-versions.json`. When Zephyr
publishes a release:

1. Add it to `supported`, and update `latest_patches` if it is the newest patch
   of its series.
2. Run the *ZephyrDB Tests* workflow manually on the branch.
3. Update the table above and the changelog.

A ZephyrDB release is needed only if the new Zephyr version requires a code
change.

## Related

- [Testing Guide](testing.md)
- [Configuration](configuration.md)
- [Project README](../README.md)
