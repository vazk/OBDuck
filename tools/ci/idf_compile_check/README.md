# ESP-IDF compile check

An ESP-IDF application whose only job is to compile and link every shippable shared component
for `esp32s3`. `tools/ci/build_firmware.sh` builds it after `fw_hub` and `fw_gauge`, so
`make firmware-build` and the CI firmware job cover it.

Why it exists: the product applications build only their own dependency closures. At the
2026-09-20 checkpoint `fw_hub` reached `link` and `crypto`, and `fw_gauge` additionally
reached `wire` and `gauge_ui`. `usb_protocol`, `nanopb`, `beacon`, `boot_identity` and
`pair_keys` were host-clean and had never been compiled by the target toolchain inside this
repository. Both product builds were green while five shared components were unproven.

`main/CMakeLists.txt` is the list of shippable components. A new component a product will use
goes there the same day. `link_loopback` and `vectors` are host-test support and are
deliberately absent; they must never reach a product image. The protocol bench's `bench_core`
is test equipment under `tools/protocol_bench/` and is not on this application's search path
at all.

Step 4 added `radio_session` and `epoch_store`, which run a round trip here, and the two
device-only radio components, `link_espnow` and `epoch_store_nvs`, which are linked but not
run, because they need Wi-Fi and NVS brought up first.

`main/compile_check_main.cpp` calls one small round trip per component and uses the result,
so each component is linked, not merely compiled. It is not a test suite; the host suites are.
Nothing here is flashed and no board runs it.

D-096 added `srp6a`, which compiles ESP-IDF's SRP6a from the copy vendored in
`lib_firmware/third_party/esp_srp` rather than through the protocomm component. It computes one
server public value here. `tools/ci/build_firmware.sh` then runs
`tools/ci/check_secret_logging.py` on this build, which fails if the compiled `esp_srp.c` still
carries the debug logging that prints the setup code.
