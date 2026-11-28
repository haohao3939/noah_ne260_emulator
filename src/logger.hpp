#pragma once

#include <string>

class ArmCpu;

namespace Logger {

std::wstring default_log_path();
void init(const std::wstring& log_path);
void register_cpu(const ArmCpu* cpu);
void install_crash_handlers();
void shutdown();

} // namespace Logger
