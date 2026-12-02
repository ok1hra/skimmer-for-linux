#pragma once
#include <memory>
#include <string>
namespace webrtc { struct StructParametersParser { template <typename... A> static std::unique_ptr<StructParametersParser> Create(A&&...) { return std::make_unique<StructParametersParser>(); } void Parse(const std::string&) {} }; }
