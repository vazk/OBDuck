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
deliberately absent; they must never reach a product image.

`main/compile_check_main.cpp` calls one small round trip per component and uses the result,
so each component is linked, not merely compiled. It is not a test suite; the host suites are.
Nothing here is flashed and no board runs it.
