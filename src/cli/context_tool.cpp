#include "context_tool.hpp"
#include "cli_common.hpp"
#include "memix/view.hpp"

#include <string>
#include <string_view>
#include <vector>

#ifndef _WIN32
#include "detail/scope_exit.hpp"
#include "detail/view_context.hpp"
#include "memix/fs.hpp"

#include <cerrno>
#include <fcntl.h>
#include <format>
#include <spawn.h>
#include <stdlib.h> // NOLINT(modernize-deprecated-headers): POSIX mkdtemp
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <system_error>
#include <tuple>
#include <unistd.h>
#include <utility>

#ifdef __APPLE__
#include <crt_externs.h>
#elifndef __linux__
extern char **environ; // NOLINT: POSIX process environment
#endif

namespace memix::cli_detail {
namespace {
VoidResult system_failure(std::string_view operation, int code) {
  return unexpected_error(std::format("context tool: {}: {}", operation,
                                      std::generic_category().message(code)));
}

VoidResult run_tool(std::vector<std::string> command, const fs::path &output) {
  std::vector<char *> argv;
  argv.reserve(command.size() + 1);
  for (auto &arg : command)
    argv.push_back(arg.data());
  argv.push_back(nullptr);

  // A sibling file keeps stdout outside the input tree and avoids pipe limits.
  posix_spawn_file_actions_t actions{};
  int error = posix_spawn_file_actions_init(&actions);
  if (error != 0)
    return system_failure("initialize spawn", error);
  const scope_exit destroy(
      [&] { std::ignore = posix_spawn_file_actions_destroy(&actions); });
  error = posix_spawn_file_actions_addopen(
      &actions, STDOUT_FILENO, output.c_str(), O_WRONLY | O_CREAT | O_EXCL,
      S_IRUSR | S_IWUSR);
  if (error != 0)
    return system_failure("redirect stdout", error);
#ifdef __APPLE__
  char *const *env = *_NSGetEnviron();
#else
  char *const *env = environ;
#endif
  pid_t child{};
  error = posix_spawnp(&child, command.front().c_str(), &actions, nullptr,
                       argv.data(), env);
  if (error != 0)
    return system_failure(command.front(), error);
  int status{};
  while (waitpid(child, &status, 0) < 0) {
    if (errno != EINTR)
      return system_failure("waitpid", errno);
  }
  if (!WIFEXITED(status))
    return unexpected_error("context tool terminated abnormally");
  if (WEXITSTATUS(status) != 0)
    return unexpected_error(
        std::format("context tool exited with status {}", WEXITSTATUS(status)));
  return {};
}
} // namespace

VoidResult
attach_tool_context(const ViewService &service, const ViewReference &reference,
                    std::string_view name, const std::string &tool,
                    const std::vector<std::string> &args) {
  const auto temp = fs::temp_directory_path();
  if (!temp)
    return unexpected_error(temp.error());
  auto pattern = (*temp / "memix-context-XXXXXX").string();
  if (mkdtemp(pattern.data()) == nullptr)
    return system_failure("create temporary directory", errno);
  const fs::path root(pattern);
  scope_exit cleanup([&] { std::ignore = fs::remove_all(root); });
  const auto input = root / "view";
  if (mkdir(input.c_str(), S_IRWXU) != 0)
    return system_failure("create input directory", errno);
  const auto snapshot =
      detail::copy_context_input(service, reference, name, input);
  if (!snapshot)
    return unexpected_error(snapshot.error());

  std::vector<std::string> command{tool};
  command.insert(command.end(), args.begin(), args.end());
  command.push_back(input.string());
  const auto output = root / "stdout";
  auto ran = run_tool(std::move(command), output);
  if (!ran)
    return ran;
  const auto bytes = fs::read_text_file(output);
  if (!bytes)
    return unexpected_error(bytes.error());
  const auto removed = fs::remove_all(root);
  if (!removed)
    return unexpected_error(removed.error());
  cleanup.release();
  const auto saved =
      service.attach_context(*snapshot, {.name = name, .contents = *bytes});
  if (!saved)
    return unexpected_error(saved.error());
  return {};
}
} // namespace memix::cli_detail
#else
namespace memix::cli_detail {
VoidResult attach_tool_context(const ViewService &, const ViewReference &,
                               std::string_view, const std::string &,
                               const std::vector<std::string> &) {
  return unexpected_error("view context --tool is unsupported on Windows");
}
} // namespace memix::cli_detail
#endif
