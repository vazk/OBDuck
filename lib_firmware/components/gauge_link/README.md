# `gauge_link` — the Gauge's side of the radio

MVP step 5. Two things, both host-tested over `link_loopback`:

- `radio_config_from_bundle()`: what the Gauge's radio needs from its validated bundle, copied
  out before a commit can reuse the storage — channel, project, its own stable ID and logical
  address (D-084), broadcast key, the Hub's stable ID and the shared pair root, and the
  dictionary, parsed and not bound. No Hub MAC: that comes from the beacon.
- `HubJoin`: docs/14 § ProjectBeacon. A `CANDIDATE_HUB` beacon's link-level source MAC
  (from `rt_receiver::HubReceiver::take_candidate()`) goes through `beacon::HubPeerBinding`;
  a candidate is installed at logical address 0x01 in the session and as the native peer
  with its LMK through `radio_runner::install_peer()`; a pairwise `GetStatus` follows, and only
  a `StatusReport` under the pair key that names the provisioned project and Hub commits the
  binding. A verified Hub is never evicted by a candidate. Asked again every second until
  proved.

RT does not wait for the join: the beacon binds the dictionary, and RT is group-authenticated.

| Test | What it covers |
|---|---|
| `gauge_link_test` | configuration from the bundle; beacon, install, proof, matching LMKs on both ends; RT into the interpreter; a held group blank whole (D-084); a silent Hub; another dictionary; higher and lower revisions; a wrong pair root; a report naming another Hub; a link that refuses the peer; a candidate at another MAC kept off a verified Hub; a pending candidate replaced within a one-peer link; a bound Gauge told OUT_OF_SYNC blank at once; a Hub restart blank until its new boot's beacon (D-086) |
| `hub_roster_test` | the Hub's half: `hub_runtime::Roster` from a bundle, peers at each Gauge's address, a refused entry, two Gauges joining, an address that is not the roster position, a full roster and a courier within fw_hub's encrypted-peer limit and the eighth Gauge refused under ESP-IDF's default, the Hub's ctl `GetStatus` reporting its real state |

Both run on bundles that `validate_bundle()` accepted, built in `test/radio_rig.hpp`.
