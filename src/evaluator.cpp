#include "modass/evaluator.hpp"

#include <algorithm>
#include <cmath>

namespace modass {
namespace {

double animation_progress(const ScalarAnimation& animation, double time_ms) {
    if (animation.end_ms <= animation.start_ms) {
        return time_ms >= animation.start_ms ? 1.0 : 0.0;
    }
    const double linear = std::clamp(
        (time_ms - animation.start_ms) / (animation.end_ms - animation.start_ms), 0.0, 1.0);
    return std::pow(linear, animation.acceleration);
}

}  // namespace

double evaluate_spacing(const StyleState& style, double time_ms) {
    double value = style.spacing;
    for (const auto& animation : style.spacing_animations) {
        if (time_ms < animation.start_ms) {
            continue;
        }
        value = animation.from + (animation.to - animation.from) *
                                     animation_progress(animation, time_ms);
    }
    return value;
}

double evaluate_event_opacity(const Event& event, double time_ms) {
    if (time_ms < 0.0 || (event.duration_ms > 0.0 && time_ms > event.duration_ms)) {
        return 0.0;
    }
    double opacity = 1.0;
    if (event.fade_in_ms > 0.0 && time_ms < event.fade_in_ms) {
        opacity *= std::clamp(time_ms / event.fade_in_ms, 0.0, 1.0);
    }
    if (event.fade_out_ms > 0.0 && event.duration_ms > 0.0) {
        const double fade_start = event.duration_ms - event.fade_out_ms;
        if (time_ms > fade_start) {
            opacity *= std::clamp((event.duration_ms - time_ms) / event.fade_out_ms, 0.0, 1.0);
        }
    }
    return opacity;
}

std::optional<Point> evaluate_position(const StyleState& style, double time_ms,
                                       double duration_ms) {
    if (style.move) {
        const double start = style.move->start_ms;
        const double end = style.move->end_ms > start ? style.move->end_ms : duration_ms;
        const double amount = end <= start
                                  ? (time_ms >= start ? 1.0 : 0.0)
                                  : std::clamp((time_ms - start) / (end - start), 0.0, 1.0);
        return Point{
            style.move->from.x + (style.move->to.x - style.move->from.x) * amount,
            style.move->from.y + (style.move->to.y - style.move->from.y) * amount,
        };
    }
    return style.position;
}

}  // namespace modass
