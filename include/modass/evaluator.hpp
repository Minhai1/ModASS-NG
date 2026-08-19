#pragma once

#include "modass/model.hpp"

namespace modass {

double evaluate_spacing(const StyleState& style, double time_ms);
double evaluate_event_opacity(const Event& event, double time_ms);
std::optional<Point> evaluate_position(const StyleState& style, double time_ms,
                                       double duration_ms);

}  // namespace modass
