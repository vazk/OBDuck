# `provisioning_flash` — the provisioning stores on ESP-IDF partitions

Device only, deliberately thin. `provisioning` holds the power-safety, the formats and every
rule; it is written against the `SlotStorage` and `StagingFlash` interfaces and host-tested
against flash that loses power on command. This component maps those two interfaces onto
`esp_partition` and finds the three labelled partitions (`prov_a`, `prov_b`, `prov_stage`) that
each application's `partitions.csv` provides.

A Gauge has three more (D-094): the display slots `disp_a` and `disp_b` and the object staging
slot `disp_stage`, appended after `prov_stage` in `fw_gauge/partitions.csv`.
`find_display_partitions()` finds them, and the same two classes serve them: `display_bundle`'s
slots and `object_store`'s staging are written against the same two interfaces.
