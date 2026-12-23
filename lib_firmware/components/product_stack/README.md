# `product_stack` — one device's product-protocol stack, assembled

Device only, but for one file. Every rule it relies on is host-tested in `usb_protocol`,
`usb_transport` and `provisioning`. What remains here is building those objects from the flash
partitions and the chip's identity, once, so `fw_hub`, `fw_gauge` and `fw_bridge` share one
wiring instead of three that drift. It also carries the injected dictionary check, the one
place the display component's canonical parser is connected to the provisioning validator.

For the radio (MVP step 4b), `Config::on_configuration` hands the application the validated
active bundle once, inside `start()`, before the product task can take a commit that would
reuse its storage; `Config::status_source` supplies `GetStatus`'s live half; `telemetry()`,
`telemetry_subscribed()` and `telemetry_granted_hz()` let the Bridge publish events.

`topic_plan.cpp` is the exception to "device only", with a host build and a host test: it turns
the provisioned dictionary into the Hub's RT plan (`rt_publisher::TopicPlan`) with the same
canonical parser, so `fw_hub` never depends on `gauge_ui` itself.
