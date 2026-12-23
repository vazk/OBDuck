# `provisioning_flash` — the provisioning stores on ESP-IDF partitions

Device only, deliberately thin. `provisioning` holds the power-safety, the formats and every
rule; it is written against the `SlotStorage` and `StagingFlash` interfaces and host-tested
against flash that loses power on command. This component maps those two interfaces onto
`esp_partition` and finds the three labelled partitions (`prov_a`, `prov_b`, `prov_stage`) that
each application's `partitions.csv` provides.
