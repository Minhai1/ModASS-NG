#pragma once

#include "modass/model.hpp"

#include <optional>
#include <string_view>

namespace modass {

Event parse_event_text(std::string_view text, double duration_ms = 0.0);
Event parse_event_text(std::string_view text, double duration_ms, const StyleState& base_style);
Document parse_ass_document(std::string_view ass_document);
std::optional<Event> parse_first_dialogue(std::string_view ass_document);

}  // namespace modass
