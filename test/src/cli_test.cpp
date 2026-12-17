#include "cli/tui_model.hpp"
#include "detail/scope_exit.hpp"
#include "memix/fs.hpp"
#include "memix/store.hpp"
#include "memix/version.hpp"
#include "memix/view.hpp"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <random>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace fs = memix::fs;

namespace {

class TemporaryDirectory {
public:
  TemporaryDirectory() {
    const auto root = fs::temp_directory_path();
    REQUIRE(root);
    std::random_device random;
    path_ = *root
          / std::format(
              "memix-cli-{}-{}",
              std::chrono::steady_clock::now().time_since_epoch().count(),
              random());
    REQUIRE(fs::create_directories(path_));
  }

  ~TemporaryDirectory() {
    std::error_code error;
    const std::filesystem::recursive_directory_iterator end;
    for (std::filesystem::recursive_directory_iterator it(path_, error);
         !error && it != end; it.increment(error)) {
      std::filesystem::permissions(it->path(),
                                   std::filesystem::perms::owner_all,
                                   std::filesystem::perm_options::add, error);
    }
    static_cast<void>(fs::remove_all(path_));
  }

  const fs::path &path() const { return path_; }

private:
  fs::path path_;
};

void write_file(const fs::path &path, std::string_view contents) {
  std::ofstream file(path, std::ios::binary);
  REQUIRE(file);
  file << contents;
  REQUIRE(file);
}

std::string
read_text(const fs::path &path, std::ios::openmode mode = std::ios::in) {
  std::ifstream file(path, mode);
  REQUIRE(file);
  return {std::istreambuf_iterator<char>(file),
          std::istreambuf_iterator<char>()};
}

std::string shell_quote(std::string_view value) {
#ifdef _WIN32
  std::string quoted{"\""};
  for (const char character : value) {
    if (character == '"') {
      quoted += "\\\"";
    } else {
      quoted.push_back(character);
    }
  }
  quoted.push_back('"');
#else
  std::string quoted{"'"};
  for (const char character : value) {
    if (character == '\'') {
      quoted += "'\\''";
    } else {
      quoted.push_back(character);
    }
  }
  quoted.push_back('\'');
#endif
  return quoted;
}

std::string binary_path(const char *fallback, const char *override_name) {
  const char *override_path = std::getenv(override_name);
  return override_path != nullptr && override_path[0] != '\0' ? override_path
                                                              : fallback;
}

std::string unified_binary() {
  return binary_path(MEMIX_TEST_BINARY, "MEMIX_TEST_BINARY_OVERRIDE");
}

struct CliResult {
  int status;
  std::string output;
  std::string error;
};

CliResult run_binary(const fs::path &directory, std::string_view binary,
                     const std::vector<std::string> &arguments) {
  const auto output = directory / "stdout.txt";
  const auto error = directory / "stderr.txt";
  std::string command = shell_quote(binary);
  for (const auto &argument : arguments) {
    command += " " + shell_quote(argument);
  }
  command += " >" + shell_quote(output.string());
  command += " 2>" + shell_quote(error.string());
#ifdef _WIN32
  command = "\"" + command + "\"";
#endif
  const int status = std::system(command.c_str()); // NOLINT(cert-env33-c)
  return {status, read_text(output), read_text(error)};
}

CliResult
run(const fs::path &directory, const std::vector<std::string> &arguments) {
  return run_binary(directory, unified_binary(), arguments);
}

CliResult run_command(const fs::path &directory, std::string_view command,
                      const std::vector<std::string> &arguments) {
  std::vector<std::string> full{
      std::string(command),
      "--store-root",
      (directory / "store with spaces").string(),
  };
  full.append_range(arguments);
  return run(directory, full);
}

std::string latest_environment(const fs::path &directory) {
  const auto text = read_text(directory / "stdout.txt");
  const std::string prefix = "\"result\":{\"kind\":\"environment\",\"id\":\"";
  const auto begin = text.find(prefix);
  REQUIRE(begin != std::string::npos);
  return text.substr(begin + prefix.size(), 64);
}

} // namespace

TEST_CASE("unified CLI discovers namespaces and reports versions", "[cli]") {
  TemporaryDirectory directory;
  const auto &root = directory.path();
  for (const std::vector<std::string> &arguments :
       {std::vector<std::string>{}, {"--help"}, {"-h"}}) {
    const auto result = run(root, arguments);
    REQUIRE(result.status == 0);
    REQUIRE(result.error.empty());
    REQUIRE(result.output.contains("Usage: memix"));
    REQUIRE(result.output.contains("store"));
    REQUIRE(result.output.contains("view"));
    REQUIRE(result.output.contains("tui"));
    REQUIRE(result.output.contains("agent"));
    REQUIRE(result.output.contains("skill"));
  }
  const auto version = run(root, {"--version"});
  REQUIRE(version.status == 0);
  REQUIRE(version.error.empty());
  REQUIRE(version.output == std::format("memix {}\n", MEMIX_VERSION));
  for (const auto *command : {"store", "view", "tui", "agent", "skill"}) {
    const auto help = run(root, {command, "--help"});
    REQUIRE(help.status == 0);
    REQUIRE(help.error.empty());
    REQUIRE(help.output.contains(std::format("Usage: memix {}", command)));
    REQUIRE(run(root, {"--help", command}).output == help.output);
    REQUIRE(run(root, {command, "--version"}).output == version.output);
    REQUIRE(run(root, {"--version", command}).output == version.output);
  }
}

TEST_CASE("agent guides are bundled deterministic and store independent",
          "[cli][agent]") {
  TemporaryDirectory directory;
  const auto &root = directory.path();
  const auto store = (root / "absent store").string();
  const auto blocker = root / "not a directory";
  write_file(blocker, "do not modify\n");
  const auto copied_binary = root / fs::path(unified_binary()).filename();
  REQUIRE(fs::copy_file(unified_binary(), copied_binary));
  std::error_code permission_error;
  std::filesystem::permissions(
      copied_binary, std::filesystem::perms::owner_exec,
      std::filesystem::perm_options::add, permission_error);
  REQUIRE_FALSE(permission_error);
  for (const auto *topic :
       {"guide", "recall", "save", "compose", "attach", "recovery"}) {
    CAPTURE(topic);
    const auto result = run(root, {"--store-root", store, "agent", topic});
    REQUIRE(result.status == 0);
    REQUIRE(result.error.empty());
    // Embedded bytes have no string-literal escaping or trailing terminator.
    const auto markdown = read_text(fs::path(MEMIX_TEST_AGENT_GUIDE_DIR)
                                        / std::format("{}.md", topic),
                                    std::ios::in | std::ios::binary);
    REQUIRE(result.output
            == std::format("<!-- memix {} agent {} -->\n\n{}", MEMIX_VERSION,
                           topic, markdown));
    REQUIRE_FALSE(result.output.contains("\x1b"));
    REQUIRE_FALSE(result.output.contains("references/"));
    const auto standalone = run_binary(
        root, copied_binary.string(),
        {"agent", topic, "--store-root", (blocker / "store").string()});
    REQUIRE(standalone.status == 0);
    REQUIRE(standalone.error.empty());
    REQUIRE(standalone.output == result.output);
    const auto help = run(root, {"agent", topic, "--help"});
    REQUIRE(help.status == 0);
    REQUIRE(help.output.contains("Usage: memix agent"));
  }
  const auto guide = run(root, {"agent", "guide"});
  for (const auto *topic :
       {"recall", "save", "compose", "attach", "recovery"}) {
    REQUIRE(guide.output.contains(std::format("memix agent {}", topic)));
  }
  REQUIRE(run(root, {"agent"}).output.contains("Usage: memix agent"));
  const auto exists = fs::exists(store);
  REQUIRE(exists);
  REQUIRE_FALSE(*exists);
  REQUIRE(read_text(blocker) == "do not modify\n");
}

TEST_CASE("agent guides keep common workflows within reading budgets",
          "[cli][agent]") {
  TemporaryDirectory directory;
  const auto load = [&directory](const char *topic) {
    const auto result = run(directory.path(), {"agent", topic});
    REQUIRE(result.status == 0);
    REQUIRE(result.error.empty());
    return result.output;
  };
  // Whitespace-delimited word counts, including the CLI banner, not tokens.
  // Keep common workflows small without encouraging extra mandatory topics.
  const auto word_count = [](const std::string &text) {
    std::istringstream stream(text);
    return std::distance(std::istream_iterator<std::string>(stream),
                         std::istream_iterator<std::string>());
  };
  const auto guide_words = word_count(load("guide"));
  REQUIRE(guide_words <= 220);
  REQUIRE(guide_words + word_count(load("recall")) <= 650);
  REQUIRE(guide_words + word_count(load("save")) <= 550);
  for (const auto *topic : {"compose", "attach", "recovery"}) {
    CAPTURE(topic);
    REQUIRE(word_count(load(topic)) <= 450);
  }
}

TEST_CASE("agent rejects unknown topics and malformed arguments",
          "[cli][agent]") {
  TemporaryDirectory directory;
  const auto store = (directory.path() / "absent store").string();
  for (const std::vector<std::string> &arguments :
       {std::vector<std::string>{"unknown"},
        {"guide", "save"},
        {"guide", "--json"},
        {"--store-root"},
        {"--unknown"},
        {"unknown", "--help"}}) {
    auto full = std::vector<std::string>{"--store-root", store, "agent"};
    full.append_range(arguments);
    const auto result = run(directory.path(), full);
    REQUIRE(result.status != 0);
    REQUIRE(result.output.empty());
    REQUIRE_FALSE(result.error.empty());
  }
  const auto exists = fs::exists(store);
  REQUIRE(exists);
  REQUIRE_FALSE(*exists);
}

TEST_CASE("unified CLI provides nested help", "[cli]") {
  TemporaryDirectory directory;
  for (const auto *command :
       {"list", "ingest", "cat", "tree", "expose", "rm"}) {
    const auto help = run(directory.path(), {"store", command, "--help"});
    REQUIRE(help.status == 0);
    REQUIRE(
        help.output.contains(std::format("Usage: memix store {}", command)));
    REQUIRE(help.error.empty());
  }
  for (const auto *command :
       {"define", "find", "resolve", "freshness", "quests", "stats", "list",
        "tree", "ls", "cat", "select", "compose", "show", "activate",
        "generations", "rollback", "deactivate", "status"}) {
    const auto help = run(directory.path(), {"view", command, "--help"});
    REQUIRE(help.status == 0);
    REQUIRE(help.output.contains(std::format("Usage: memix view {}", command)));
    REQUIRE(help.error.empty());
  }
}

TEST_CASE("unified CLI rejects invalid dispatch without touching the store",
          "[cli]") {
  TemporaryDirectory directory;
  const auto store = (directory.path() / "absent store").string();
  const std::vector<std::vector<std::string>> invalid{
      {"unknown"},
      {"--unknown"},
      {"--store-root"},
      {"--store-root", store},
      {"store"},
      {"view"},
      {"store", "unknown"},
      {"view", "unknown"},
      {"tui", "--unknown"},
      {"store", "--unknown"},
      {"view", "--unknown"},
      {"store", "rules"},
      {"store", "--store-root", store, "ingest"},
      {"store", "--store-root", store, "ingest", "--type", "rules", "a.md"},
  };
  for (const auto &arguments : invalid) {
    const auto result = run(directory.path(), arguments);
    REQUIRE(result.status != 0);
    REQUIRE_FALSE(result.error.empty());
    REQUIRE(result.output.empty());
  }
  for (const auto *command : {"store", "view", "tui"}) {
    const auto result =
        run(directory.path(), {"--store-root", store, command, "--help"});
    REQUIRE(result.status == 0);
  }
  const auto exists = fs::exists(store);
  REQUIRE(exists);
  REQUIRE_FALSE(*exists);
}

TEST_CASE("unified CLI preserves global options and option terminators",
          "[cli]") {
  TemporaryDirectory directory;
  const auto &root = directory.path();
  const auto store = (root / "store with spaces").string();
  const auto source = root / "source with spaces.txt";
  write_file(source, "literal namespace-like path\n");
  REQUIRE(run(root, {"--store-root=" + store, "store", "ingest", "--type",
                     "rules", "--dest=view", source.string()})
              .status
          == 0);
  const auto expected = run_command(root, "store", {"list", "--json"});
  REQUIRE(expected.status == 0);
  for (const std::vector<std::string> &arguments :
       {std::vector<std::string>{"--store-root", store, "store", "list",
                                 "--json"},
        {"store", "--store-root", store, "list", "--json"},
        {"store", "list", "--json", "--store-root", store}}) {
    const auto result = run(root, arguments);
    REQUIRE(result.status == 0);
    REQUIRE(result.error.empty());
    REQUIRE(result.output == expected.output);
  }
  const auto content =
      run_command(root, "store", {"cat", "--type", "rules", "--", "view"});
  REQUIRE(content.status == 0);
  REQUIRE(content.output == "literal namespace-like path\n");
  // The parser rejects this positional; it must not turn it into help.
  const auto result =
      run_command(root, "store", {"cat", "--type", "rules", "--", "--help"});
  REQUIRE(result.status != 0);
  REQUIRE(result.error.contains("unexpected argument: --help"));
  REQUIRE(result.output.empty());
}

TEST_CASE("unified CLI forwards option-like store roots literally", "[cli]") {
  TemporaryDirectory directory;
  const auto &root = directory.path();
  std::error_code error;
  const auto original_directory = std::filesystem::current_path(error);
  REQUIRE_FALSE(error);
  const auto binary = std::filesystem::absolute(unified_binary(), error);
  REQUIRE_FALSE(error);
  const memix::scope_exit restore_directory([&original_directory] {
    std::error_code restore_error;
    std::filesystem::current_path(original_directory, restore_error);
  });
  std::filesystem::current_path(root, error);
  REQUIRE_FALSE(error);

  const auto source = root / "input.md";
  write_file(source, "selected option-like store\n");
  const auto invoke = [&](const std::vector<std::string> &arguments) {
    return run_binary(root, binary.string(), arguments);
  };
  for (const auto *store :
       {"-data", "--help", "--version", "--", "-data with spaces"}) {
    CAPTURE(store);
    const auto option = std::format("--store-root={}", store);
    const auto ingest = invoke({
        "store",
        option,
        "ingest",
        "--type",
        "rules",
        "--dest",
        "entry.md",
        source.string(),
    });
    INFO(ingest.error);
    REQUIRE(ingest.status == 0);
    const auto content =
        invoke({option, "store", "cat", "--type", "rules", "entry.md"});
    INFO(content.error);
    REQUIRE(content.status == 0);
    REQUIRE(content.error.empty());
    REQUIRE(content.output == "selected option-like store\n");

    for (const auto *command : {"store", "view", "tui"}) {
      CAPTURE(command);
      const auto expected = invoke({command, option, "--help"});
      const auto forwarded = invoke({option, command, "--help"});
      REQUIRE(expected.status == 0);
      REQUIRE(expected.error.empty());
      REQUIRE(forwarded.status == 0);
      REQUIRE(forwarded.error.empty());
      REQUIRE(forwarded.output == expected.output);
    }
  }
}

TEST_CASE("unified CLI preserves store view and activation workflows",
          "[cli]") {
  TemporaryDirectory directory;
  const auto &root = directory.path();
  const auto source = root / "input.md";
  const auto attachment = root / "workspace" / ".memory";
  REQUIRE(fs::create_directories(attachment.parent_path()));
  const auto ingest = [&] {
    return run_command(
        root, "store",
        {"ingest", "--type", "rules", "--dest", "AGENTS.md", source.string()});
  };
  const auto build = [&] {
    const auto selected = run_command(root, "view",
                                      {"select", "--source", "rules/AGENTS.md",
                                       "--intent", "CLI selection", "--json"});
    INFO(selected.error);
    REQUIRE(selected.status == 0);
    const std::string prefix = "\"id\":\"";
    const auto begin = selected.output.find(prefix);
    REQUIRE(begin != std::string::npos);
    const auto id = selected.output.substr(begin + prefix.size(), 64);
    return run_command(
        root, "view",
        {"compose", "--mount", id, "--intent", "CLI composition", "--json"});
  };
  const auto activate = [&](const std::string &environment) {
    return run_command(root, "view",
                       {"activate", environment, "--into", attachment.string(),
                        "--mode", "copy"});
  };
  write_file(source, "first generation\n");
  REQUIRE(ingest().status == 0);
  REQUIRE(build().status == 0);
  const auto first = latest_environment(root);
  const auto view_output = [&](const std::vector<std::string> &arguments) {
    const auto result = run_command(root, "view", arguments);
    INFO(result.error);
    REQUIRE(result.status == 0);
    REQUIRE(result.error.empty());
    return result.output;
  };
  REQUIRE(view_output({"list", "--json"}).contains(first));
  REQUIRE(view_output({"show", first, "--json"}).contains(first));
  REQUIRE(view_output({"tree", first, "--json"}).contains("rules/AGENTS.md"));
  REQUIRE(view_output({"cat", first, "rules/AGENTS.md"})
          == "first generation\n");
  REQUIRE(activate(first).status == 0);
  REQUIRE(read_text(attachment / "rules" / "AGENTS.md")
          == "first generation\n");
  write_file(source, "second generation\n");
  REQUIRE(ingest().status == 0);
  REQUIRE(build().status == 0);
  const auto second = latest_environment(root);
  REQUIRE(first != second);
  REQUIRE(activate(second).status == 0);
  REQUIRE(read_text(attachment / "rules" / "AGENTS.md")
          == "second generation\n");
  const auto status = view_output({"status", "--into", attachment.string()});
  REQUIRE(status.contains("active: true\n"));
  REQUIRE(status.contains("generation: 2\n"));
  REQUIRE(status.contains(second));
  const auto generations =
      view_output({"generations", "--into", attachment.string()});
  constexpr std::size_t kDisplayIdLength = 12;
  REQUIRE(generations.contains(first.substr(0, kDisplayIdLength)));
  REQUIRE(generations.contains(second.substr(0, kDisplayIdLength)));
  REQUIRE(run_command(root, "view", {"rollback", "--into", attachment.string()})
              .status
          == 0);
  REQUIRE(read_text(attachment / "rules" / "AGENTS.md")
          == "first generation\n");
  REQUIRE(
      run_command(root, "view", {"deactivate", "--into", attachment.string()})
          .status
      == 0);
  REQUIRE(run_command(root, "view", {"status", "--into", attachment.string()})
              .output
          == "active: false\n");
  REQUIRE(
      run_command(root, "store", {"rm", "--type", "rules", "AGENTS.md"}).status
      == 0);
  REQUIRE(run_command(root, "store", {"tree", "--all", "--json"}).output
          == "[]\n");
  REQUIRE(run_command(root, "view", {"cat", first, "rules/AGENTS.md"}).output
          == "first generation\n");
}

TEST_CASE("unified binary runs without sibling executables", "[cli]") {
  TemporaryDirectory directory;
  const auto isolated = directory.path() / "isolated";
  REQUIRE(fs::create_directories(isolated));
#ifdef _WIN32
  const auto executable = isolated / "renamed memix.exe";
#else
  const auto executable = isolated / "renamed memix";
#endif
  std::error_code error;
  REQUIRE(std::filesystem::copy_file(unified_binary(), executable, error));
  REQUIRE_FALSE(error);
  for (const auto *command : {"store", "view", "tui"}) {
    const auto result =
        run_binary(directory.path(), executable.string(), {command, "--help"});
    REQUIRE(result.status == 0);
    REQUIRE(result.output.contains(std::format("Usage: memix {}", command)));
  }
  const auto store = (directory.path() / "absent").string();
  REQUIRE(run_binary(directory.path(), executable.string(),
                     {"store", "--store-root", store, "list", "--json"})
              .output
          == "[]\n");
  REQUIRE(run_binary(directory.path(), executable.string(),
                     {"view", "--store-root", store, "list", "--json"})
              .output
          == "[]\n");
}

#ifdef __linux__
TEST_CASE(
    "environment metadata commands verify large files with bounded memory",
    "[cli][view][memory]") {
#ifdef __SANITIZE_ADDRESS__
  SKIP("AddressSanitizer reserves more virtual memory than this test allows.");
#elifdef __has_feature
#if __has_feature(address_sanitizer)
  SKIP("AddressSanitizer reserves more virtual memory than this test allows.");
#endif
#endif
  TemporaryDirectory directory;
  const auto &root = directory.path();
  const auto source = root / "large.bin";
  write_file(source, "large payload\n");
  constexpr std::uintmax_t kPayloadBytes = std::uintmax_t{64} * 1024U * 1024U;
  std::error_code error;
  std::filesystem::resize_file(source, kPayloadBytes, error);
  REQUIRE_FALSE(error);
  const memix::Store store(root / "store with spaces");
  REQUIRE(store.ingest_file({.type = memix::MemoryObjectType::Documents,
                             .source_path = source,
                             .context_path = "large.bin",
                             .message = "large payload"}));
  const auto small = root / "small.md";
  write_file(small, "small payload\n");
  REQUIRE(store.ingest_file({.type = memix::MemoryObjectType::Documents,
                             .source_path = small,
                             .context_path = "small.md",
                             .message = "small payload"}));
  const memix::ViewService views(store);
  const auto expression = views.expression_from_sources(
      {"documents/large.bin", "documents/small.md"});
  REQUIRE(expression);
  const auto selected = views.select(*expression);
  REQUIRE(selected);

  // Limit only a fresh CLI subprocess, not Catch2 or the fixture setup. The
  // previous full-buffer verification aborts even for ls/list at this limit.
  const auto limited = [&](const std::vector<std::string> &arguments) {
    std::vector<std::string> shell_arguments{
        "-c",
        "ulimit -c 0 && ulimit -v 131072 && exec \"$@\"",
        "memix-limited",
        unified_binary(),
        "view",
        "--store-root",
        store.root().string(),
    };
    shell_arguments.append_range(arguments);
    const auto result = run_binary(root, "/bin/sh", shell_arguments);
    INFO(result.error);
    REQUIRE(result.status == 0);
    return result.output;
  };
  const auto composed = limited({"compose", "--mount", selected->id, "--json"});
  CHECK(composed.contains("\"kind\":\"environment\""));
  const auto environment = latest_environment(root);
  CHECK(limited({"list", "--json"}).contains(environment));
  CHECK(limited({"ls", environment, "documents", "--json"})
            .contains("documents/large.bin"));
  CHECK(limited({"tree", environment, "--depth", "2", "--json"})
            .contains("documents/small.md"));
  CHECK(limited({"cat", environment, "documents/small.md"})
        == "small payload\n");
  CHECK(limited({"show", environment, "--json"})
            .contains("memix.view.environment.v1"));
  const auto attachment = root / "attachment";
  CHECK(limited({"activate", environment, "--into", attachment.string()})
            .contains(environment));
  CHECK(read_text(attachment / "documents/small.md") == "small payload\n");
}
#endif

TEST_CASE("environment lists show compact bindings and preserve JSON",
          "[cli][view-list]") {
  const std::string header =
      std::format("{:<66}{:>10}{:>8}{:>12}\n", "ENVIRONMENT", "BINDINGS",
                  "FILES", "SIZE_BYTES");
  for (const auto binding_count : {1U, 2U, 12U}) {
    CAPTURE(binding_count);
    TemporaryDirectory directory;
    const auto root = directory.path();
    const auto empty = run_command(root, "view", {"list"});
    REQUIRE(empty.status == 0);
    CHECK(empty.error.empty());
    CHECK(empty.output == header);
    CHECK(run_command(root, "view", {"list", "--json"}).output == "[]\n");

    const auto source = root / "shared.md";
    constexpr std::string_view contents = "shared context\n";
    write_file(source, contents);
    const memix::Store store(root / "store with spaces");
    REQUIRE(store.ingest_file({
        .type = memix::MemoryObjectType::Rules,
        .source_path = source,
        .context_path = "AGENTS.md",
        .message = {},
    }));
    const memix::ViewService views(store);
    const auto expression = views.expression_from_sources({"rules/AGENTS.md"});
    REQUIRE(expression);
    const auto derivation = views.select(*expression);
    REQUIRE(derivation);
    std::vector<memix::ViewEnvironmentBinding> bindings;
    for (auto index = 0U; index < binding_count; ++index) {
      bindings.push_back({
          .mount = std::format("mount-{}", index),
          .derivation_id = derivation->id,
      });
    }
    const auto environment = views.compose(bindings);
    REQUIRE(environment);
    REQUIRE(environment->derivations.size() == 1);
    const auto size_bytes = binding_count * contents.size();

    const auto plain = run_command(root, "view", {"list"});
    REQUIRE(plain.status == 0);
    CHECK(plain.error.empty());
    CHECK(plain.output
          == header
                 + std::format("{:<66}{:>10}{:>8}{:>12}\n", environment->id,
                               binding_count, binding_count, size_bytes));

    const auto json = run_command(root, "view", {"list", "--json"});
    REQUIRE(json.status == 0);
    CHECK(json.error.empty());
    CHECK(json.output
          == std::format(
              "[{{\"id\":\"{}\",\"binding_count\":{},\"file_count\":{},"
              "\"size_bytes\":{}}}]\n",
              environment->id, binding_count, binding_count, size_bytes));
  }
}

TEST_CASE("view CLI exposes typed selection composition and independent "
          "derivation reads",
          "[cli][d2]") {
  TemporaryDirectory directory;
  const auto root = directory.path();
  const auto source = root / "input.md";
  write_file(source, "independent\n");
  REQUIRE(run_command(root, "store",
                      {"ingest", "--type", "rules", "--dest", "AGENTS.md",
                       source.string()})
              .status
          == 0);
  const auto invoke = [&](const std::vector<std::string> &args) {
    const auto result = run_command(root, "view", args);
    INFO(result.error);
    REQUIRE(result.status == 0);
    return result.output;
  };
  const auto field = [](const std::string &json, std::string_view name) {
    const auto prefix = std::format("\"{}\":\"", name);
    const auto at = json.find(prefix);
    REQUIRE(at != std::string::npos);
    return json.substr(at + prefix.size(), 64);
  };
  const auto selected =
      invoke({"select", "--source", "rules/AGENTS.md", "--json"});
  CHECK(selected.contains("\"kind\":\"derivation\""));
  const auto d = field(selected, "id");
  const auto dq = field(selected, "quest");
  CHECK(invoke({"list", "--json"}) == "[]\n");
  CHECK(invoke({"list", "--kind", "derivation", "--json"}).contains(d));
  CHECK(invoke({"show", "derivation:" + d, "--json"})
            .contains("memix.view.derivation.v1"));
  CHECK(invoke({"cat", "derivation:" + d, "rules/AGENTS.md"})
        == "independent\n");
  const auto summary = root / "summary.md";
  write_file(summary, "summary\n");
  const auto ref = "derivation:" + d;
  invoke({"context", ref, "summary.md", "--from", summary.string()});
  CHECK(invoke({"context", ref}) == "summary.md\n");
  CHECK(invoke({"context", ref, "summary.md"}) == "summary\n");
  const auto tree = invoke({"tree", ref, "--json"});
  CHECK_FALSE(tree.contains("summary.md"));
  CHECK(tree.contains("rules/AGENTS.md"));
  write_file(summary, "updated\n");
  invoke({"context", ref, "summary.md", "--from", summary.string()});
  CHECK(invoke({"context", ref, "summary.md"}) == "updated\n");
  CHECK(run_command(root, "view",
                    {"context", ref, "../bad", "--from", summary.string()})
            .status
        != 0);
  CHECK(invoke({"ls", "derivation:" + d, "rules", "--json"})
            .contains("rules/AGENTS.md"));
  const auto denied = run_command(
      root, "view",
      {"activate", "derivation:" + d, "--into", (root / "denied").string()});
  CHECK(denied.status != 0);
  CHECK(denied.error.contains("compose"));
  CHECK_FALSE(fs::exists(root / "denied").value_or(true));
  CHECK(invoke({"list", "--json"}) == "[]\n");
  const auto definition =
      invoke({"define", "--kind", "composition", "--mount", d + "=left",
              "--mount", d + "=right", "--json"});
  CHECK(definition.contains("\"result_kind\":\"environment\""));
  CHECK(invoke({"list", "--json"}) == "[]\n");
  const auto eq = field(definition, "ir_hash");
  const auto resolved = invoke({"resolve", eq, "--json"});
  CHECK(resolved.contains("\"kind\":\"environment\""));
  const auto e = field(resolved, "id");
  CHECK(invoke({"context", e}).empty());
#ifdef _WIN32
  const auto unsupported = run_command(
      root, "view", {"context", ref, "summary.md", "--tool", "unused"});
  CHECK(unsupported.status != 0);
  CHECK(unsupported.error.contains("unsupported on Windows"));
#else
  const auto script = root / "context tool.sh";
  const auto marker = root / "tool input path";
  write_file(script, R"(set -eu
printf %s "$3" > "$1"
test ! -e "$3/README.md"
test ! -e "$3/summary.md"
printf %s "$2"
cat "$3/rules/AGENTS.md"
printf changed > "$3/rules/AGENTS.md"
echo diagnostic >&2
)");
  const auto generate = [&](std::string_view name) {
    return run_command(root, "view",
                       {
                           "context",
                           ref,
                           std::string(name),
                           "--tool",
                           "sh",
                           "--arg",
                           script.string(),
                           "--arg",
                           marker.string(),
                           "--arg=--literal $(echo expanded); ",
                       });
  };
  CHECK(generate("../bad").status != 0);
  CHECK(
      run_command(root, "view",
                  {"context", ref, "--tool", "touch", "--arg", marker.string()})
          .status
      != 0);
  CHECK(run_command(root, "view",
                    {"context", ref, "summary.md", "--tool", "touch", "--arg",
                     marker.string(), "--from", summary.string()})
            .status
        != 0);
  CHECK_FALSE(fs::exists(marker).value_or(true));
  CHECK(run_command(root, "view", {"context", ref, "summary.md", "--arg", "x"})
            .status
        != 0);
  const auto generated = generate("summary.md");
  INFO(generated.error);
  REQUIRE(generated.status == 0);
  CHECK(generated.output.empty());
  CHECK(generated.error.contains("diagnostic"));
  CHECK_FALSE(fs::exists(read_text(marker)).value_or(true));
  constexpr std::string_view expected =
      "--literal $(echo expanded); independent\n";
  CHECK(invoke({"context", ref, "summary.md"}) == expected);
  write_file(script, R"(printf %s "$3" > "$1"
printf partial
exit 7
)");
  CHECK(generate("summary.md").status != 0);
  CHECK_FALSE(fs::exists(read_text(marker)).value_or(true));
  CHECK(run_command(root, "view",
                    {"context", ref, "summary.md", "--tool",
                     (root / "missing").string()})
            .status
        != 0);
  CHECK(invoke({"context", ref, "summary.md"}) == expected);
  write_file(script, R"(set -eu
test ! -e "$1/README.md"
cat "$1/left/rules/AGENTS.md" "$1/right/rules/AGENTS.md"
)");
  invoke({"context", e, "both", "--tool", "sh", "--arg", script.string()});
  CHECK(invoke({"context", e, "both"}) == "independent\nindependent\n");
#endif
  CHECK(invoke({"cat", "environment:" + e, "right/rules/AGENTS.md"})
        == "independent\n");
  CHECK(invoke({"cat", e, "left/rules/AGENTS.md"}) == "independent\n");
  CHECK(invoke({"show", e, "--json"}).contains("memix.view.environment.v1"));
  CHECK(
      invoke({"freshness", eq, "--json"}).contains("\"kind\":\"environment\""));
  CHECK(invoke({"quests", "--json"}).contains("\"latest_result\":{"));
  CHECK(invoke({"stats", dq, "--json"}).contains("\"read_count\":3"));
  CHECK(invoke({"stats", dq, "--json"}).contains("\"ls_count\":1"));
  CHECK(invoke({"stats", eq, "--json"}).contains("\"read_count\":2"));
  const memix::ViewService views{memix::Store(root / "store with spaces")};
  REQUIRE(views.list_derivations()->size() == 1);
  CHECK(
      run_command(root, "view", {"build", "--source", "rules/AGENTS.md"}).status
      != 0);
  CHECK(run_command(root, "view", {"compose", "--view", e}).status != 0);
  const auto derivation = views.resolve_derivation(d);
  REQUIRE(derivation);
  const auto &blob = derivation->resolved_files.front().blob;
  const auto bytes = blob.object_dir / blob.content_path;
  REQUIRE(fs::permissions(bytes, fs::perms::owner_all));
  write_file(bytes, "corrupted\n");
#ifndef _WIN32
  REQUIRE(fs::remove(marker));
  CHECK(run_command(root, "view",
                    {"context", ref, "summary.md", "--tool", "touch", "--arg",
                     marker.string()})
            .status
        != 0);
  CHECK_FALSE(fs::exists(marker).value_or(true));
#endif
  const auto failed =
      run_command(root, "view", {"cat", "derivation:" + d, "rules/AGENTS.md"});
  CHECK(failed.status != 0);
  CHECK(failed.output.empty());
  CHECK(invoke({"stats", dq, "--json"}).contains("\"read_count\":3"));
}

TEST_CASE("TUI recognizes Derivation locators without environment fallback",
          "[cli][tui-navigation]") {
  TemporaryDirectory directory;
  const auto root = directory.path();
  const auto help = run_command(root, "tui", {"--help"});
  REQUIRE(help.status == 0);
  CHECK(help.output.contains("derivations/ID"));

  const auto missing = run_command(root, "tui", {"derivations/abc123"});
  CHECK(missing.status != 0);
  CHECK(missing.output.empty());
  CHECK(missing.error.contains("derivation"));
  CHECK_FALSE(missing.error.contains("unsupported type"));
  CHECK_FALSE(missing.error.contains("locator"));

  const auto invalid = run_command(root, "tui", {"derivations/XYZ"});
  CHECK(invalid.status != 0);
  CHECK(invalid.error.contains("lowercase hexadecimal"));
}

TEST_CASE("selection CLI describes Store sources",
          "[cli][tui-navigation]") {
  TemporaryDirectory directory;
  const auto root = directory.path();
  for (const auto *command : {"select", "define"}) {
    CAPTURE(command);
    const auto help = run_command(root, "view", {command, "--help"});
    REQUIRE(help.status == 0);
    CHECK(help.output.contains("Store source locator"));
  }
  const auto rejected = run_command(
      root, "view",
      {"select", "--source", "rules/AGENTS.md", "--target", "file_tree"});
  CHECK(rejected.status != 0);
  CHECK(rejected.output.empty());
}

TEST_CASE("TUI snapshots preserve typed frozen views without usage receipts",
          "[cli][tui-navigation]") {
  TemporaryDirectory directory;
  const auto root = directory.path();
  const auto source = root / "input.md";
  constexpr std::string_view contents = "frozen context\n";
  write_file(source, contents);
  const memix::Store store(root / "store with spaces");
  const auto ingest = [&] {
    return store.ingest_file({
        .type = memix::MemoryObjectType::Rules,
        .source_path = source,
        .context_path = "AGENTS.md",
        .message = {},
    });
  };
  REQUIRE(ingest());
  const memix::ViewService views(store);
  const auto expression = views.expression_from_sources({"rules/AGENTS.md"});
  REQUIRE(expression);
  const auto derivation = views.select(*expression);
  REQUIRE(derivation);
  const auto selected = memix::tui::resolve_view_snapshot(
      views, {
                 .kind = memix::ViewObjectKind::Derivation,
                 .id = derivation->id.substr(0, memix::tui::kShortIdLength),
             });
  REQUIRE(selected);
  CHECK(selected->reference.kind == memix::ViewObjectKind::Derivation);
  CHECK(selected->reference.id == derivation->id);
  REQUIRE(selected->files.size() == 1);
  CHECK(selected->files.front().output_path == fs::path("rules/AGENTS.md"));
  CHECK_FALSE(memix::tui::resolve_view_snapshot(
      views,
      {.kind = memix::ViewObjectKind::Environment, .id = derivation->id}));
  const auto before_composition = views.list_environments();
  REQUIRE(before_composition);
  CHECK(before_composition->empty());

  const auto environment = views.compose({
      {.mount = "left", .derivation_id = derivation->id},
      {.mount = "right", .derivation_id = derivation->id},
  });
  REQUIRE(environment);
  const auto composed = memix::tui::resolve_view_snapshot(
      views, {
                 .kind = memix::ViewObjectKind::Environment,
                 .id = environment->id.substr(0, memix::tui::kShortIdLength),
             });
  REQUIRE(composed);
  CHECK(composed->reference.kind == memix::ViewObjectKind::Environment);
  CHECK(composed->reference.id == environment->id);
  CHECK(composed->files.size() == 2);
  CHECK_FALSE(memix::tui::resolve_view_snapshot(
      views,
      {.kind = memix::ViewObjectKind::Derivation, .id = environment->id}));
  const auto tree =
      memix::tui::view_tree_snapshot(composed->files, "left/rules");
  REQUIRE(tree.path_exists);
  REQUIRE(tree.rows.size() == 1);
  CHECK(tree.rows.front().title == "AGENTS.md");

  write_file(source, "new source content\n");
  REQUIRE(ingest());
  const auto selected_file =
      views.read_output(selected->reference, "rules/AGENTS.md", false);
  REQUIRE(selected_file);
  CHECK(selected_file->contents == contents);
  const auto composed_file =
      views.read_output(composed->reference, "left/rules/AGENTS.md", false);
  REQUIRE(composed_file);
  CHECK(composed_file->contents == contents);
  const auto selected_stats = views.quest_stats(derivation->ir_hash);
  const auto composed_stats = views.quest_stats(environment->ir_hash);
  REQUIRE(selected_stats);
  REQUIRE(composed_stats);
  CHECK(selected_stats->read_count == 0);
  CHECK(composed_stats->read_count == 0);
  CHECK(selected_stats->activation_count == 0);
  CHECK(composed_stats->activation_count == 0);
}
