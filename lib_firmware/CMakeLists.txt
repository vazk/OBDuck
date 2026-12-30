# Host build root for lib_firmware.
#
# This is NOT an ESP-IDF project. It builds the same component sources with the host
# compiler so protocol and transport code can be unit-tested on a laptop, which CLAUDE.md
# requires: "Do not write protocol logic that can only be tested on hardware."
#
# Run it through the root Makefile: `make host-test`.

cmake_minimum_required(VERSION 3.20)
project(obduck_lib_firmware_host LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "" FORCE)
endif()

include(cmake/obduck_host.cmake)

enable_testing()

add_subdirectory(host/test_support)

# Components, listed explicitly. There is no glob: a new component is not in the host build
# until someone adds a line here, and that line is the reminder to add its host tests too.
add_subdirectory(components/link)
add_subdirectory(components/link_loopback)

# Host-test support for the committed schema/testvectors/ corpus. Listed first among the
# components that use it, because their test executables link it.
add_subdirectory(components/vectors)

# The frozen MVP radio wire format (docs/14-wire-format.md, D-044 through D-046).
add_subdirectory(components/crypto)
add_subdirectory(components/pair_keys)
add_subdirectory(components/wire)
add_subdirectory(components/beacon)
add_subdirectory(components/boot_identity)

# ESP-IDF's SRP6a, vendored from the pinned ESP-IDF (D-096), for the V1 provisioning bootstrap.
# Listed after crypto, whose vendored mbedTLS it links.
add_subdirectory(components/srp6a)

# Device C's side of the V1 provisioning bootstrap around that SRP6a (D-096), and the firmware
# runner for vector class 12.
add_subdirectory(components/bootstrap)

# The frozen rules above assembled into one send path and one receive path over `link`, with
# every refusal counted by reason (MVP-PLAN.md step 4). Its tests run over link_loopback,
# faults included.
add_subdirectory(components/radio_session)

# The ctl transport above radio_session's one protected ctl frame (D-074, D-077), and the
# firmware runner for vector class 13.
add_subdirectory(components/ctl_transport)

# What a ctl request means: the envelope, Echo, GetStatus and every radio mutation refused.
add_subdirectory(components/ctl_dispatch)

# The task that owns the radio, in one order: received frames, RT, then ctl; and the peer
# install that keeps the session and the link's native table together.
add_subdirectory(components/radio_runner)

# The persisted transmit epoch (D-045) over one durable cell. The NVS cell itself is
# device-only, in epoch_store_nvs, and is not listed here.
add_subdirectory(components/epoch_store)

# The frozen MVP Console USB product protocol (docs/17-mvp-usb-protocol.md, D-047, D-048).
add_subdirectory(components/usb_protocol)

# The vendored nanopb runtime and the generated .pb sources (D-059).
add_subdirectory(components/nanopb)

# The V1 join proof's bodies, A's and B's verifier and C's prover (D-097), and the firmware runner
# for vector class 16. Listed after nanopb and pair_keys, which it links.
add_subdirectory(components/join_proof)

# The Gauge's runtime dictionary, layout interpreter, freshness evaluation, burn-in policy
# and simulated signal source (MVP-PLAN.md step 3). Everything that decides WHAT to draw;
# nothing that draws. Listed after `wire` and `crypto`, which it links.
add_subdirectory(components/gauge_ui)

# The Gauge's renderer (D-100, GV7): a RenderPlan drawn with LVGL 9.6.0 in the compiled styles,
# its tests, and the golden render harness. Its host/lvgl.cmake finds or fetches the pinned LVGL,
# and skips these targets loudly when it can do neither.
add_subdirectory(components/gauge_render)

# The Hub's CAN channel: the mode ladder (docs/15-can-modes.md) over a hardware-neutral
# controller seam, and LAWICEL SLCAN on top of it (D-038). MVP-PLAN.md step 1. The TWAI
# implementation of the controller, `can_twai`, is device-only and is not listed here.
add_subdirectory(components/can)
add_subdirectory(components/slcan)

# The product protocol as a session over a byte stream: reassembly, whole replies, and the
# commit-then-restart ordering of docs/17 transaction step 6. Links usb_protocol.
add_subdirectory(components/usb_transport)

# The per-device provisioning bundle (D-068), its validation, the configuration store and
# the commit-path activator, R3. Listed after nanopb and usb_protocol, which it links
# publicly, and after gauge_ui, whose parser its test uses.
add_subdirectory(components/provisioning)
add_subdirectory(components/display_bundle)  # D-094: the bundle format, its slots and activator

# The typed object transfer's flash staging slot (D-094), over provisioning's StagingFlash, and
# the firmware runner for usb_object_exchanges_v1.json. Listed after provisioning, which it
# links.
add_subdirectory(components/object_store)

# MVP step 4b (D-069): the Hub's RT publication from a simulated source, and the receive-only
# Bridge's decode and freshness. Both run over link_loopback; the publisher links no display
# component, the Bridge's receiver uses gauge_ui's dictionary and freshness tracking.
add_subdirectory(components/rt_publisher)

# The Hub's runtime as a directly attached Console sees it: its own RT as TelemetryEvent
# (D-081). Its test drives the real publisher over link_loopback with the plan and layout
# product_stack reads from the committed dictionary.
add_subdirectory(components/hub_runtime)

# Only product_stack's host-buildable half: the Hub's RT plan from its dictionary, through the
# parser provisioning already injects. The rest of product_stack is device-only.
add_subdirectory(components/product_stack)

# A receiver's view of the Hub's RT, shared by the Bridge and the Gauge: binding and freshness
# by D-084's rule. Then the Bridge's TelemetryEvent over it.
add_subdirectory(components/rt_receiver)
add_subdirectory(components/bridge_rx)

# The Gauge's radio configuration and its join: a beacon's candidate Hub installed as a peer,
# then proved by a pairwise GetStatus (step 5). Its test runs a Hub and a Gauge, each on its own
# radio runner, over link_loopback.
add_subdirectory(components/gauge_link)

# V1's end-to-end envelopes (D-097, D-098): the envelope, its gate and its challenges, then the
# Hub's end of class 10 and a Gauge's end of class 11, each with its vector runner. Listed after
# nanopb, boot_identity and crypto, which they link. The Bridge links none of them.
add_subdirectory(components/e2e_envelope)
add_subdirectory(components/hub_admin)
add_subdirectory(components/gauge_management)

# The protocol bench's logic (MVP-PLAN.md step 4). Test equipment, built here so its host
# tests run with everything else, but kept outside components/ so that no product build can
# find it: it carries the committed vectors' public test keys, which D-060 keeps out of every
# product. Listed last because it links radio_session, epoch_store and link_loopback.
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../tools/protocol_bench/components/bench_core
    ${CMAKE_CURRENT_BINARY_DIR}/protocol_bench/bench_core)
