# `product_stack` — one device's product-protocol stack, assembled

Device only, but for three files. Every rule it relies on is host-tested in `usb_protocol`,
`usb_transport` and `provisioning`. What remains here is building those objects from the flash
partitions and the chip's identity, once, so `fw_hub`, `fw_gauge` and `fw_bridge` share one
wiring instead of three that drift. It also carries the injected dictionary check, the one
place the display component's canonical parser is connected to the provisioning validator.

For the radio (MVP step 4b), `Config::on_configuration` hands the application the validated
active bundle once, inside `start()`, before the product task can take a commit that would
reuse its storage; `Config::status_source` supplies `GetStatus`'s live half;
`Config::command_executor` is the Hub's domain behind `ExecuteCommand`, checked through the one
`boot_identity::CommandTarget` the stack holds for the boot, whose nonce is the one `Hello` and
`GetStatus` report (`command_target()`, D-082); `telemetry()`,
`telemetry_subscribed()` and `telemetry_granted_hz()` let the Bridge, and the Hub's view of its
own RT, publish events.

For a Gauge's layouts (MVP step 7b, D-094), `Config::display_bundles` finds the `disp_a`,
`disp_b` and `disp_stage` partitions, runs the boot selection before the product task starts,
hands the chosen layout to `Config::on_display`, and gives the dispatcher the object family and
`IdentifyGauge`. `set_display_profile()` is called once the panel identifies, and
`identify_showing()` is the render task's question. The digest is sized for a display bundle as
well as a provisioning bundle. Every new buffer is in PSRAM.

`gauge_display.cpp` assembles that in display_bundle's boot order over storage interfaces, so
it is host-built: `product_stack_display_test` tests the wiring, and display_bundle's
`display_bundle_exchange_vector_test` runs `usb_object_exchanges_v1.json` against it with the
real activator.

`topic_plan.cpp` and `telemetry_layout.cpp` are the other exceptions to "device only", with a host
build and host tests: they turn the provisioned dictionary into the Hub's RT plan
(`rt_publisher::TopicPlan`) and its Console view's layout (`hub_runtime::TelemetryLayout`, D-081)
with the same canonical parser, so `fw_hub` never depends on `gauge_ui` itself. The layout's tests
are `hub_runtime`'s, which drive the publisher with both.
