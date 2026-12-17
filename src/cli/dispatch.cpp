#include "commands.hpp"

#include "cli_common.hpp"

#include <argum/parser.h>

#include <format>
#include <ranges>
#include <string>
#include <vector>

namespace {

void print_help() {
  memix::cli_detail::print_command_help("memix", R"(
Memory:
  store  Save and browse source files
  view   Build views and activate them in a workspace
  tui    Explore memory in the terminal

Agents:
  agent  Read workflow guides
  skill  Install and manage the agent skill

Examples:
  memix store tree --all --depth 2
  memix view find "coding rules" --compact
  memix agent guide
)");
}

} // namespace

int memix::cli::run(const std::vector<std::string> &arguments) {
  Argum::Parser parser;
  cli_detail::CommonOptions options;
  cli_detail::add_common_options(parser, options);
  const auto logger = cli_detail::make_logger("memix");

  // With no positionals registered, parsing stops at the namespace. Its
  // remaining arguments (including '--') belong exclusively to that CLI.
  const auto parsed = parser.parseUntilUnknown(arguments);
  if (!parsed) {
    logger->error("{}", parsed.error()->message());
    return 1;
  }
  if (parsed->empty()) {
    if (options.version_requested) {
      cli_detail::print_version();
      return 0;
    }
    if (options.help_requested || arguments.empty()) {
      print_help();
      return 0;
    }
    logger->error("a command is required: store|view|tui|agent|skill");
    return 1;
  }

  const std::string &command = parsed->front();
  using EntryPoint = int (*)(const std::vector<std::string> &);
  EntryPoint entry = nullptr;
  if (command == "store") {
    entry = run_store;
  } else if (command == "view") {
    entry = run_view;
  } else if (command == "agent") {
    entry = run_agent;
  } else if (command == "skill") {
    entry = run_skill;
  } else if (command == "tui") {
    entry = run_tui;
  } else {
    logger->error(
        "unsupported command `{}`; expected store|view|tui|agent|skill",
        command);
    return 1;
  }

  std::vector<std::string> forwarded;
  if (!options.store_root.empty()) {
    // Keep paths beginning with '-' literal during the namespace's parse.
    forwarded.push_back(
        std::format("--store-root={}", options.store_root.string()));
  }
  if (options.help_requested) {
    forwarded.emplace_back("--help");
  }
  if (options.version_requested) {
    forwarded.emplace_back("--version");
  }
  forwarded.append_range(*parsed | std::views::drop(1));
  return entry(forwarded);
}
