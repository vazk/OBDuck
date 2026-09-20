# `fw_hub` — Hub firmware (device A)

Thin ESP-IDF application for the **Hub**: the only device with a vehicle-bus connection, the
sole legitimate `rt` publisher, the run logger, and the network manager. See D-042 and D-043
for the naming, and [`../docs/12-system-overview.md`](../docs/12-system-overview.md) § 1 for
the component inventory.

**MVP target.** Built across steps 1, 2, 5, 7 and 8 of
[`../rollout/MVP-PLAN.md`](../rollout/MVP-PLAN.md).

This application stays thin. Acquisition, dictionary, transport, manager, security and logger
logic lives in [`../lib_firmware`](../lib_firmware) so it builds and unit-tests on the host
against `link_loopback`.

With a valid provisioned project, the Hub starts RT automatically on each normal boot.
`SetStreaming` is a Console-only, current-boot override; it never grants a Gauge control and
never starts logging or changes CAN transmit mode.

---

## Layout

```
CMakeLists.txt        ESP-IDF project; points EXTRA_COMPONENT_DIRS at ../lib_firmware/components
sdkconfig.defaults    applied on first configure; sdkconfig itself is generated and ignored
main/                 app_main and nothing else
```

`set(COMPONENTS main)` in `CMakeLists.txt` limits the build to `main` and its dependency
closure, so host-test-only components such as `link_loopback` never reach the image.

## Build

```
make firmware-build
```

from the repository root. It builds this application and `fw_gauge` with the ESP-IDF version
pinned in [`../versions.json`](../versions.json), and reports `SKIPPED` — building nothing —
when `idf.py` is not on PATH.

**No ESP-IDF build of this application has ever been run.** The scaffold was written on a
machine with no ESP-IDF installed. The first successful `idf.py build` is what makes it real;
until then treat these files as written-to-spec, not verified.
