#pragma once

#include "memix/view.hpp"

#include <string_view>

namespace memix::detail {
// Destination must be a fresh private directory. Return the full snapshot ID
// so publication never resolves a user-supplied prefix a second time.
[[nodiscard]] ViewResult<ViewReference>
copy_context_input(const ViewService &service, ViewReference reference,
                   std::string_view name, const fs::path &destination);
} // namespace memix::detail
