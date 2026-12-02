#pragma once
#include <string>
#include <string_view>
namespace webrtc { class FieldTrialsView { public: std::string Lookup(std::string_view) const { return ""; } }; }
