# `product_stack` — one device's product-protocol stack, assembled

Device only. Every rule it relies on is host-tested in `usb_protocol`, `usb_transport` and
`provisioning`. What remains here is building those objects from the flash partitions and the
chip's identity, once, so `fw_hub` and `fw_gauge` share one wiring instead of two that drift.
It also carries the injected dictionary check, the one place the display component's canonical
parser is connected to the provisioning validator.
