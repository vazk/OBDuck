# `epoch_store_nvs` — device only

The persisted transmit epoch's cell, as one NVS key. `epoch_store` holds every rule (the
tri-state load, the read-back after each store, the forward-only epoch) and is host-tested;
this component is the three NVS calls under it, so it has no host build.

| NVS result of `nvs_get_u16` | Cell read | Sequencer |
|---|---|---|
| `ESP_OK` | `VALUE` | loads it, persists +1, transmits |
| `ESP_ERR_NVS_NOT_FOUND` | `ABSENT` | a fresh device: persists 1, transmits |
| anything else | `FAILED` | `LOAD_FAILED`: transmits nothing this boot |

A store is `nvs_set_u16` followed by `nvs_commit`, and `epoch_store` then reads the key back.

The application calls `nvs_flash_init()` once, before opening the cell; Wi-Fi keeps its
calibration data in the same partition, so no component owns it. Each user names its own
namespace. The protocol bench uses `obduck_bench`; the product's namespace is chosen when
step 5 puts the radio in a product.
