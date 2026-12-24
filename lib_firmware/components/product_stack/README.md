# `product_stack` — one device's product-protocol stack, assembled

Device only, but for one file. Every rule it relies on is host-tested in `usb_protocol`,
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

`topic_plan.cpp` and `telemetry_layout.cpp` are the exceptions to "device only", with a host
build and host tests: they turn the provisioned dictionary into the Hub's RT plan
(`rt_publisher::TopicPlan`) and its Console view's layout (`hub_runtime::TelemetryLayout`, D-081)
with the same canonical parser, so `fw_hub` never depends on `gauge_ui` itself. The layout's tests
are `hub_runtime`'s, which drive the publisher with both.
