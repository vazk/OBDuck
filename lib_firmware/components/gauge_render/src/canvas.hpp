#pragma once

// Draws a primitive list into an LVGL layer, from inside an object's LV_EVENT_DRAW_MAIN.
//
// Only what crosses the layer's clip area is drawn: LVGL calls a widget's draw once for each part
// of the screen it refreshes, so a value change that invalidated a few hundred pixels draws a few
// primitives, not the widget.

#include "prims.hpp"

#include "lvgl.h"

namespace obduck {
namespace gauge_render {

void draw_prims(const PrimList& list, lv_layer_t* layer);

}  // namespace gauge_render
}  // namespace obduck
