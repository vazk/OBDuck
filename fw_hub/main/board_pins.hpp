#pragma once

// MVP Hub prototype pin map: ESP32-S3-MINI Nano S3-N16R8 with an SN65HVD230 breakout.
//
// The record behind these numbers is hardware/mvp-hub/pin-budget.md. Change both together;
// a pin that exists only here is a pin nobody checked.

namespace obduck_hub {
namespace board {

// The hardware string a provisioning bundle's `hardware` field must equal. Hello reports it
// in `hardware_revision`, the one field the protocol has for it, so it must fit 24 characters.
const char* const HARDWARE_STRING = "obduck-hub-mvp";

// TWAI TX to the transceiver's D input (breakout pin CTX). Not a strapping, flash, PSRAM or
// USB pin, and wired to nothing else on this board (checked on the unit, 2026-10-25).
constexpr int CAN_TX_GPIO = 4;

// TWAI RX from the transceiver's R output (breakout pin CRX).
constexpr int CAN_RX_GPIO = 5;

// Whether the `TX_ENABLE` OR gate (docs/15-can-modes.md) is fitted on this board. It is not:
// the SN74LVC1G32 is not on the bench. With no gate there is no sense input either, so the
// firmware reports the gate disabled and refuses CAN modes 1 and 2. When the gate is fitted
// and its polarity verified on a scope, this becomes true and a sense GPIO is added here.
constexpr bool TX_GATE_FITTED = false;

}  // namespace board
}  // namespace obduck_hub
