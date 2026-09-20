// Layout is data; these two helpers only fill and copy structs.
//
// They live in their own translation unit so nothing about constructing a layout is
// entangled with the interpreter that reads one.

#include "obduck/gauge_ui/layout.hpp"

#include <cstring>

namespace obduck {
namespace gauge_ui {

bool View::add(const Widget& widget) {
    if (widget_count >= MAX_WIDGETS_PER_VIEW) {
        return false;
    }
    widgets[widget_count] = widget;
    widget_count++;
    return true;
}

Widget make_widget(const char* signal_name, WidgetKind kind, float range_min, float range_max) {
    Widget widget;
    widget.kind = kind;
    widget.range_min = range_min;
    widget.range_max = range_max;
    if (signal_name != nullptr) {
        const std::size_t length = std::strlen(signal_name);
        if (length + 1 <= MAX_SIGNAL_NAME_BYTES) {
            std::memcpy(widget.signal_name, signal_name, length + 1);
        }
    }
    return widget;
}

}  // namespace gauge_ui
}  // namespace obduck
