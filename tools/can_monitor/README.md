# `can_monitor` — bench monitor for the Hub's SLCAN port

A development tool for MVP-PLAN.md step 1 and step 2's capture work. It is not the Console:
the Console shows decoded telemetry over the product protocol, and that does not exist yet.
This page shows raw CAN traffic from the Hub's SLCAN interface, live, in a browser.

```
pip install pyserial
python3 tools/can_monitor/monitor.py
```

It opens <http://127.0.0.1:8765/> in the default browser. It finds the Hub by sending the
LAWICEL version query to each `/dev/cu.usbmodem*` port, opens it at 500 kbit/s, and reads the
Hub's log port beside it. Name either port with `--slcan` and `--log`, the rate with
`--bitrate`, and the page's port with `--port`. `--no-browser` prints the address without
opening it, for a session over SSH or a page already open in a tab.

## What the page shows

| | |
|---|---|
| Connection | Found, open and receiving; open but the bus is quiet; or not found |
| Valid frames | Lines that parse as a well-formed LAWICEL frame, with the malformed and refused (BELL) counts beside them |
| Frames per second, distinct IDs | Over the last second, and since the monitor started |
| Controller | The SLCAN `F` status flags, polled every 2 seconds: OK, error warning, error passive, bus error, data overrun |
| Hub | The Hub's own status line: CAN mode, TX gate, its received and dropped counts, controller errors, and why it last reset |
| Frames by ID | Rate, count, DLC and data per ID. A byte that changed in the last second is highlighted, which is how a signal is found: blip the throttle and watch which bytes move |
| Candidate signals | A decode you define: ID, start byte, 1 or 2 bytes, byte order, signedness, scale, offset and unit. Click an ID's row to start one. Kept in the browser's local storage |

## What it will not show

**A measured STI signal.** Which frame carries battery voltage or outside temperature on the
2014 STI is not known yet. Finding it is step 2's job, and
`schema/vehicle/subaru-wrx-sti-2014/sti2014.dbc` is a placeholder. A decode typed into the
page is labelled a candidate. The OBD values for those quantities, PID `0x42` control module
voltage and PID `0x46` ambient air temperature, need a request on the bus, and the step 1
Hub is listen-only.

**A frozen value.** A candidate whose frame has not arrived for a second shows NO DATA, not
its last reading (PROJECT.md invariant 2).

## It never transmits

The monitor sends only `C`, `V`, `N`, `S`, `O` and `F`. No transmit command exists in it. The
Hub would refuse one in mode 0 anyway, but a listening tool should not depend on that.

The page is served on 127.0.0.1 only. It shows live vehicle traffic, and CLAUDE.md forbids
committing vehicle logs; the monitor writes nothing to disk.

## Tests

`tools/tests/test_can_monitor.py` covers the frame parser, the stream splitter, the status
line parser and the change tracking. `make schema-test` runs it with the other tool tests.
