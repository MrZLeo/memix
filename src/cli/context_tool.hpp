#pragma once

#include "cli_common.hpp"
#include "memix/view.hpp"

#include <string>
#include <string_view>
#include <vector>

namespace memix::cli_detail {
VoidResult
attach_tool_context(const ViewService &service, const ViewReference &reference,
                    std::string_view name, const std::string &tool,
                    const std::vector<std::string> &args);
} // namespace memix::cli_detail
