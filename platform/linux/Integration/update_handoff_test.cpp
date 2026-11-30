#include "update_handoff.hpp"

#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <system_error>
#include <thread>

namespace {

using rivet::update::AppImageHandoff;
using rivet::update::AppImageHandoffOptions;
using rivet::update::DetectLinuxInstallKind;
using rivet::update::LinuxInstallKind;

std::string const application_id = "org.rivet.handoff-test";

std::string read_text(std::filesystem::path const& path) {
  std::ifstream input(path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(input)),
                     std::istreambuf_iterator<char>());
}

void write_executable(std::filesystem::path const& path,
                      std::string const& contents) {
  std::ofstream output(path, std::ios::binary | std::ios::trunc);
  output << contents;
  output.close();
  assert(output);
  assert(::chmod(path.c_str(), 0755) == 0);
}

std::string sha256_of(std::filesystem::path const& path) {
  auto const command = "sha256sum '" + path.string() + "' 2>/dev/null";
  FILE* pipe = ::popen(command.c_str(), "r");
  assert(pipe != nullptr);
  char buffer[128];
  std::string line;
  while (std::fgets(buffer, sizeof(buffer), pipe) != nullptr) line += buffer;
  int const status = ::pclose(pipe);
  assert(status == 0);
  return line.substr(0, line.find(' '));
}

std::filesystem::path updates_root() {
  char const* state = std::getenv("XDG_STATE_HOME");
  assert(state != nullptr && state[0] != '\0');
  return std::filesystem::path(state) / "Rivet" / "updates" / application_id;
}

void scratch_workspace() {
  std::error_code ec;
  std::filesystem::remove_all(updates_root(), ec);
}

// The helper waits for its launching process to exit, so every scenario
// forks: the child calls LaunchReplacement (its own pid is the one polled)
// and then either exits immediately or lingers. Returns the child pid —
// the attempt directory is named after it.
pid_t launch_from_child(std::filesystem::path const& candidate,
                        std::filesystem::path const& target,
                        AppImageHandoffOptions const& options,
                        unsigned exit_timeout_seconds, int linger_seconds) {
  pid_t const child = ::fork();
  assert(child >= 0);
  if (child == 0) {
    try {
      AppImageHandoff::LaunchReplacement(application_id, candidate, target,
                                         nullptr, exit_timeout_seconds,
                                         options);
    } catch (...) {
      std::abort();
    }
    if (linger_seconds > 0) ::sleep(linger_seconds);
    ::_exit(0);
  }
  int status = 0;
  assert(::waitpid(child, &status, 0) == child);
  assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
  return child;
}

std::filesystem::path journal_for(std::filesystem::path const& target) {
  return std::filesystem::path(target.string() + ".rivet-handoff-journal");
}

std::optional<std::filesystem::path> find_attempt(pid_t child) {
  std::error_code ec;
  for (auto const& entry :
       std::filesystem::directory_iterator(updates_root(), ec)) {
    if (!entry.is_directory(ec)) continue;
    if (entry.path().filename().string().rfind(std::to_string(child) + "-",
                                               0) == 0) {
      return entry.path();
    }
  }
  return std::nullopt;
}

struct Outcome {
  std::filesystem::path attempt;
  std::string failure;  // empty on a committed handoff
};

// A committed or rolled-back handoff deletes its journal; a failed one
// leaves the failure marker behind.
Outcome wait_for_outcome(pid_t child, std::filesystem::path const& target,
                         int timeout_seconds) {
  std::optional<std::filesystem::path> attempt;
  for (int waited = 0; waited < timeout_seconds * 20 && !attempt; ++waited) {
    attempt = find_attempt(child);
    if (!attempt) std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
  if (!attempt) {
    std::cerr << "no handoff attempt directory appeared\n";
    std::abort();
  }
  auto const deadline = std::chrono::steady_clock::now() +
                        std::chrono::seconds(timeout_seconds);
  for (;;) {
    auto const failure = *attempt / "failure.txt";
    if (std::filesystem::is_regular_file(failure)) {
      auto message = read_text(failure);
      if (!message.empty() && message.back() == '\n') {
        message.pop_back();
        return Outcome{*attempt, message};
      }
    }
    if (read_text(*attempt / "success.txt") == "committed\n" &&
        !std::filesystem::is_regular_file(journal_for(target))) {
      return Outcome{*attempt, std::string()};
    }
    if (std::chrono::steady_clock::now() > deadline) {
      std::cerr << "handoff never settled in " << attempt->string() << "\n";
      std::abort();
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
  }
}

}  // namespace

int main() {
  assert(DetectLinuxInstallKind("/tmp/RivetHost", "/tmp/App.AppImage") ==
         LinuxInstallKind::appimage);
  assert(DetectLinuxInstallKind("/opt/example/RivetHost", "") ==
         LinuxInstallKind::package_manager);
  assert(DetectLinuxInstallKind("/usr/bin/example", "") ==
         LinuxInstallKind::package_manager);
  assert(DetectLinuxInstallKind("/app/bin/RivetHost", "") ==
         LinuxInstallKind::package_manager);
  assert(DetectLinuxInstallKind("/optical/RivetHost", "  ") ==
         LinuxInstallKind::portable);
  assert(DetectLinuxInstallKind("./RivetHost", "") ==
         LinuxInstallKind::portable);

  auto const workspace = std::filesystem::temp_directory_path() /
                         ("rivet-handoff-test-" + std::to_string(::getpid()));
  std::filesystem::create_directories(workspace);
  ::setenv("XDG_STATE_HOME", workspace.string().c_str(), 1);
  scratch_workspace();

  auto const old_appimage = workspace / "old.AppImage";
  auto const new_appimage = workspace / "new.AppImage";
  std::string const old_payload = "#!/bin/sh\nsleep 4\n";
  std::string const replacement_payload = "#!/bin/sh\n# replacement version\nsleep 4\n";
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);
  auto const digest = sha256_of(new_appimage);

  // A successful exec must preserve argument boundaries and release the
  // single-instance lease before the new process begins executing.
  {
    auto const probe = workspace / "relaunch probe.AppImage";
    auto const receipt = workspace / "relaunch-receipt";
    auto const lease = workspace / "lease-released";
    write_executable(probe,
        "#!/bin/sh\n[ -f \"$2\" ] || exit 10\n"
        "printf '%s\\n' \"$3\" \"$4\" > \"$1\"\n");
    auto const child = ::fork();
    assert(child >= 0);
    if (child == 0) {
      try {
        rivet::update::RelaunchInstalledAppImage(
            probe, {receipt.string(), lease.string(), "with spaces", "$literal"},
            [&] { std::ofstream marker(lease); marker << "released"; });
      } catch (...) {
        ::_exit(11);
      }
    }
    int status = 0;
    assert(::waitpid(child, &status, 0) == child);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
    assert(read_text(receipt) == "with spaces\n$literal\n");

    bool released = false;
    bool rejected = false;
    try {
      rivet::update::RelaunchInstalledAppImage(
          workspace / "missing.AppImage", {}, [&] { released = true; });
    } catch (std::system_error const&) {
      rejected = true;
    }
    assert(rejected && !released);
  }

  // Successful handoff: the replacement survives the settle window, the
  // backup is gone, no failure marker remains, and the target now holds the
  // candidate payload.
  {
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = digest;
    options.settle_seconds = 1;
    auto const child = launch_from_child(new_appimage, old_appimage, options, 10, 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure.empty());
    assert(read_text(old_appimage) == replacement_payload);
    assert(!std::filesystem::exists(old_appimage.string() + ".rivet-backup"));
    assert(!std::filesystem::exists(outcome.attempt / "failure.txt"));
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // Hold the first transaction in its health-check window. The original
  // launching process has exited, but a competing helper must still fail.
  {
    auto const slow = workspace / "slow.AppImage";
    auto const ready = workspace / "replacement-ready";
    write_executable(slow,
        "#!/bin/sh\nprintf ready > \"$1\"\nsleep 8\n");
    AppImageHandoffOptions first;
    first.version = "2.0.0";
    first.artifact_sha256 = sha256_of(slow);
    first.settle_seconds = 4;
    first.relaunch_arguments = {ready.string()};
    auto const owner = launch_from_child(slow, old_appimage, first, 10, 0);
    for (int n = 0; n < 100 && !std::filesystem::exists(ready); ++n) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    assert(std::filesystem::exists(ready));
    AppImageHandoffOptions second;
    second.version = "3.0.0";
    second.artifact_sha256 = digest;
    second.settle_seconds = 1;
    auto const competitor =
        launch_from_child(new_appimage, old_appimage, second, 10, 0);
    assert(wait_for_outcome(competitor, old_appimage, 30).failure ==
           "transaction-busy");
    assert(wait_for_outcome(owner, old_appimage, 30).failure.empty());
    assert(read_text(old_appimage) == read_text(slow));
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // Unhealthy replacement rolls back to the previous AppImage and records
  // the failure for the next launch.
  {
    auto const crashing = workspace / "crashing.AppImage";
    write_executable(crashing, "#!/bin/sh\nexit 1\n");
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = sha256_of(crashing);
    options.settle_seconds = 1;
    auto const child = launch_from_child(crashing, old_appimage, options, 10, 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "replacement-unhealthy");
    assert(read_text(old_appimage) == old_payload);
    auto const consumed = AppImageHandoff::ConsumeFailure(application_id);
    assert(consumed && consumed->message == "replacement-unhealthy");
    assert(!AppImageHandoff::ConsumeFailure(application_id).has_value());
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // A failing rollback must preserve the backup and journal. Inject only
  // the backup-to-target rename failure, leaving normal installation intact.
  {
    auto const crashing = workspace / "rollback-failure.AppImage";
    auto const bin = workspace / "fault-bin";
    std::filesystem::create_directories(bin);
    write_executable(bin / "mv",
        "#!/bin/sh\n"
        "case \"$2\" in *.rivet-backup) exit 73;; esac\n"
        "exec /bin/mv \"$@\"\n");
    write_executable(crashing, "#!/bin/sh\nexit 1\n");
    auto const old_path = std::string(std::getenv("PATH"));
    auto const injected_path = bin.string() + ":" + old_path;
    assert(::setenv("PATH", injected_path.c_str(), 1) == 0);
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = sha256_of(crashing);
    options.settle_seconds = 1;
    auto const child = launch_from_child(crashing, old_appimage, options, 10, 0);
    assert(::setenv("PATH", old_path.c_str(), 1) == 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "rollback-failed");
    auto const backup = std::filesystem::path(old_appimage.string() + ".rivet-backup");
    assert(read_text(backup) == old_payload);
    assert(read_text(journal_for(old_appimage)).find("\"phase\":\"rollback-failed\"") !=
           std::string::npos);
    assert(!std::filesystem::exists(outcome.attempt / "success.txt"));
    // Fixture reset only: production must use explicit recovery.
    std::filesystem::remove(backup);
    std::filesystem::remove(journal_for(old_appimage));
    std::filesystem::remove_all(bin);
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // Fail publication of the installing journal, after prepared succeeded.
  // The previous complete record and original installation must survive.
  {
    auto const bin = workspace / "journal-fault-bin";
    std::filesystem::create_directories(bin);
    write_executable(bin / "mv",
        "#!/bin/sh\n"
        "case \"$2\" in *.rivet-handoff-journal.tmp.*)\n"
        "  if grep -q '\"phase\":\"installing\"' \"$2\"; then exit 74; fi;;\n"
        "esac\n"
        "exec /bin/mv \"$@\"\n");
    auto const old_path = std::string(std::getenv("PATH"));
    auto const injected_path = bin.string() + ":" + old_path;
    assert(::setenv("PATH", injected_path.c_str(), 1) == 0);
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = digest;
    options.settle_seconds = 1;
    auto const child = launch_from_child(new_appimage, old_appimage, options, 10, 0);
    assert(::setenv("PATH", old_path.c_str(), 1) == 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "journal-write-failed");
    assert(read_text(old_appimage) == old_payload);
    assert(!std::filesystem::exists(old_appimage.string() + ".rivet-backup"));
    auto const journal = read_text(journal_for(old_appimage));
    assert(journal.find("\"phase\":\"prepared\"") != std::string::npos);
    assert(journal.size() > 2 && journal.front() == '{' &&
           journal.substr(journal.size() - 2) == "}\n");
    assert(!std::filesystem::exists(outcome.attempt / "success.txt"));
    std::filesystem::remove(journal_for(old_appimage));
    std::filesystem::remove_all(bin);
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // A failed candidate flush must stop before moving the old installation.
  {
    auto const bin = workspace / "sync-fault-bin";
    std::filesystem::create_directories(bin);
    write_executable(bin / "sync",
        "#!/bin/sh\n"
        "case \"$2\" in *.rivet-staging/application.AppImage) exit 75;; esac\n"
        "exec /bin/sync \"$@\"\n");
    auto const old_path = std::string(std::getenv("PATH"));
    auto const injected_path = bin.string() + ":" + old_path;
    assert(::setenv("PATH", injected_path.c_str(), 1) == 0);
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = digest;
    options.settle_seconds = 1;
    auto const child = launch_from_child(new_appimage, old_appimage, options, 10, 0);
    assert(::setenv("PATH", old_path.c_str(), 1) == 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "staging-sync-failed");
    assert(read_text(old_appimage) == old_payload);
    assert(!std::filesystem::exists(old_appimage.string() + ".rivet-backup"));
    assert(read_text(journal_for(old_appimage)).find("\"phase\":\"installing\"") !=
           std::string::npos);
    assert(!std::filesystem::exists(outcome.attempt / "success.txt"));
    std::filesystem::remove(journal_for(old_appimage));
    std::filesystem::remove_all(bin);
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // Fail the temporary journal flush before publication of installing.
  // The prepared record must remain intact and no application may move.
  {
    auto const bin = workspace / "journal-sync-fault-bin";
    std::filesystem::create_directories(bin);
    write_executable(bin / "sync",
        "#!/bin/sh\n"
        "case \"$2\" in *.rivet-handoff-journal.tmp.*)\n"
        "  if grep -q '\"phase\":\"installing\"' \"$2\"; then exit 76; fi;;\n"
        "esac\n"
        "exec /bin/sync \"$@\"\n");
    auto const old_path = std::string(std::getenv("PATH"));
    auto const injected_path = bin.string() + ":" + old_path;
    assert(::setenv("PATH", injected_path.c_str(), 1) == 0);
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = digest;
    options.settle_seconds = 1;
    auto const child = launch_from_child(new_appimage, old_appimage, options, 10, 0);
    assert(::setenv("PATH", old_path.c_str(), 1) == 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "journal-write-failed");
    assert(read_text(old_appimage) == old_payload);
    assert(!std::filesystem::exists(old_appimage.string() + ".rivet-backup"));
    auto const journal = read_text(journal_for(old_appimage));
    assert(journal.find("\"phase\":\"prepared\"") != std::string::npos);
    assert(journal.size() > 2 && journal.front() == '{' &&
           journal.substr(journal.size() - 2) == "}\n");
    assert(!std::filesystem::exists(outcome.attempt / "success.txt"));
    std::filesystem::remove(journal_for(old_appimage));
    std::filesystem::remove_all(bin);
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // Fail the directory flush after the backup has been restored. The
  // transaction must not claim a durable rollback or discard its journal.
  {
    auto const crashing = workspace / "rollback-sync-failure.AppImage";
    auto const bin = workspace / "rollback-sync-fault-bin";
    std::filesystem::create_directories(bin);
    write_executable(crashing, "#!/bin/sh\nexit 1\n");
    write_executable(bin / "sync",
        "#!/bin/sh\n"
        "if [ \"$#\" -eq 2 ] && [ -f \"$2/old.AppImage.rivet-handoff-journal\" ]; then\n"
        "  j=\"$2/old.AppImage.rivet-handoff-journal\"\n"
        "  if grep -q '\"phase\":\"rollback-started\"' \"$j\" &&\n"
        "     [ ! -e \"$2/old.AppImage.rivet-backup\" ]; then exit 77; fi\n"
        "fi\n"
        "exec /bin/sync \"$@\"\n");
    auto const old_path = std::string(std::getenv("PATH"));
    auto const injected_path = bin.string() + ":" + old_path;
    assert(::setenv("PATH", injected_path.c_str(), 1) == 0);
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = sha256_of(crashing);
    options.settle_seconds = 1;
    auto const child = launch_from_child(crashing, old_appimage, options, 10, 0);
    assert(::setenv("PATH", old_path.c_str(), 1) == 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "rollback-failed");
    assert(read_text(old_appimage) == old_payload);
    assert(read_text(journal_for(old_appimage)).find("\"phase\":\"rollback-failed\"") !=
           std::string::npos);
    assert(!std::filesystem::exists(outcome.attempt / "success.txt"));
    std::filesystem::remove(journal_for(old_appimage));
    std::filesystem::remove_all(bin);
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // The replacement is running, but cleanup has not been durably
  // committed. A failed directory flush must leave the committing record.
  {
    auto const bin = workspace / "commit-sync-fault-bin";
    std::filesystem::create_directories(bin);
    write_executable(bin / "sync",
        "#!/bin/sh\n"
        "if [ \"$#\" -eq 2 ] && [ -f \"$2/old.AppImage.rivet-handoff-journal\" ]; then\n"
        "  j=\"$2/old.AppImage.rivet-handoff-journal\"\n"
        "  if grep -q '\"phase\":\"committing\"' \"$j\" &&\n"
        "     [ ! -e \"$2/old.AppImage.rivet-backup\" ]; then exit 78; fi\n"
        "fi\n"
        "exec /bin/sync \"$@\"\n");
    auto const old_path = std::string(std::getenv("PATH"));
    auto const injected_path = bin.string() + ":" + old_path;
    assert(::setenv("PATH", injected_path.c_str(), 1) == 0);
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = digest;
    options.settle_seconds = 1;
    auto const child = launch_from_child(new_appimage, old_appimage, options, 10, 0);
    assert(::setenv("PATH", old_path.c_str(), 1) == 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "commit-sync-failed");
    assert(read_text(old_appimage) == replacement_payload);
    assert(read_text(journal_for(old_appimage)).find("\"phase\":\"committing\"") !=
           std::string::npos);
    assert(!std::filesystem::exists(outcome.attempt / "success.txt"));
    // Reset the test fixture only; do not perform recovery in production.
    std::filesystem::remove(journal_for(old_appimage));
    std::filesystem::remove_all(bin);
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // An unsupported or failed backup link must leave the original executable
  // untouched and preserve the journal for explicit recovery.
  {
    auto const bin = workspace / "link-fault-bin";
    std::filesystem::create_directories(bin);
    write_executable(bin / "ln", "#!/bin/sh\nexit 79\n");
    auto const old_path = std::string(std::getenv("PATH"));
    auto const injected_path = bin.string() + ":" + old_path;
    assert(::setenv("PATH", injected_path.c_str(), 1) == 0);
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = digest;
    options.settle_seconds = 1;
    auto const child = launch_from_child(new_appimage, old_appimage, options, 10, 0);
    assert(::setenv("PATH", old_path.c_str(), 1) == 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "replace-backup-failed");
    assert(read_text(old_appimage) == old_payload);
    assert(::access(old_appimage.c_str(), X_OK) == 0);
    assert(!std::filesystem::exists(old_appimage.string() + ".rivet-backup"));
    assert(read_text(journal_for(old_appimage)).find("\"phase\":\"installing\"") !=
           std::string::npos);
    assert(!std::filesystem::exists(outcome.attempt / "success.txt"));
    std::filesystem::remove(journal_for(old_appimage));
    std::filesystem::remove_all(bin);
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // Fail only the candidate rename. Observe that the old executable and
  // its backup still share an inode immediately before replacement.
  {
    auto const bin = workspace / "replace-fault-bin";
    std::filesystem::create_directories(bin);
    auto const probe = workspace / "same-inode-observed";
    write_executable(bin / "mv",
        "#!/bin/sh\n"
        "case \"$2\" in *.rivet-staging/application.AppImage)\n"
        "  if [ \"$3\" -ef \"$3.rivet-backup\" ] && [ -x \"$3\" ]; then\n"
        "    printf observed > '" + probe.string() + "'\n"
        "  fi\n"
        "  exit 80;;\n"
        "esac\n"
        "exec /bin/mv \"$@\"\n");
    auto const old_path = std::string(std::getenv("PATH"));
    auto const injected_path = bin.string() + ":" + old_path;
    assert(::setenv("PATH", injected_path.c_str(), 1) == 0);
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = digest;
    options.settle_seconds = 1;
    auto const child = launch_from_child(new_appimage, old_appimage, options, 10, 0);
    assert(::setenv("PATH", old_path.c_str(), 1) == 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "replace-install-failed");
    assert(read_text(probe) == "observed");
    assert(read_text(old_appimage) == old_payload);
    assert(::access(old_appimage.c_str(), X_OK) == 0);
    assert(!std::filesystem::exists(old_appimage.string() + ".rivet-backup"));
    assert(!std::filesystem::exists(journal_for(old_appimage)));
    assert(!std::filesystem::exists(outcome.attempt / "success.txt"));
    std::filesystem::remove_all(bin);
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // Kill the detached handoff after backup creation but before replacing
  // the executable. A subsequent update must preserve the unresolved
  // journal and both names of the original executable.
  {
    auto const bin = workspace / "interrupted-replace-bin";
    std::filesystem::create_directories(bin);
    auto const probe = workspace / "handoff-interrupted";
    write_executable(bin / "mv",
        "#!/bin/sh\n"
        "case \"$2\" in *.rivet-staging/application.AppImage)\n"
        "  if [ \"$3\" -ef \"$3.rivet-backup\" ] && [ -x \"$3\" ]; then\n"
        "    kill -KILL \"$PPID\" || exit 81\n"
        "    printf interrupted > '" + probe.string() + "'\n"
        "  fi\n"
        "  exit 82;;\n"
        "esac\n"
        "exec /bin/mv \"$@\"\n");
    auto const old_path = std::string(std::getenv("PATH"));
    auto const injected_path = bin.string() + ":" + old_path;
    assert(::setenv("PATH", injected_path.c_str(), 1) == 0);
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = digest;
    options.settle_seconds = 1;
    options.rollback_allowed = false;
    auto const child = launch_from_child(new_appimage, old_appimage, options, 10, 0);
    assert(::setenv("PATH", old_path.c_str(), 1) == 0);
    for (int n = 0; n < 200 && read_text(probe) != "interrupted"; ++n) {
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    assert(read_text(probe) == "interrupted");
    auto const backup = std::filesystem::path(old_appimage.string() + ".rivet-backup");
    auto const journal = journal_for(old_appimage);
    auto const previous_journal = read_text(journal);
    assert(previous_journal.find("\"phase\":\"installing\"") != std::string::npos);
    assert(std::filesystem::equivalent(old_appimage, backup));
    assert(read_text(old_appimage) == old_payload);
    assert(::access(old_appimage.c_str(), X_OK) == 0);
    auto const attempt = find_attempt(child);
    assert(attempt && !std::filesystem::exists(*attempt / "success.txt"));

    // Wait for the killed helper and its last child to release their lease.
    // A busy response is safe; retry only until the unresolved journal is seen.
    bool recovery_required = false;
    for (int n = 0; n < 5 && !recovery_required; ++n) {
      auto const retry = launch_from_child(new_appimage, old_appimage, options, 10, 0);
      auto const outcome = wait_for_outcome(retry, old_appimage, 30);
      assert(outcome.failure == "transaction-busy" ||
             outcome.failure == "recovery-required");
      recovery_required = outcome.failure == "recovery-required";
      if (!recovery_required) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    assert(recovery_required);
    assert(read_text(journal) == previous_journal);
    assert(std::filesystem::equivalent(old_appimage, backup));
    assert(read_text(old_appimage) == old_payload);
    // Fixture cleanup, not an automatic production recovery.
    std::filesystem::remove(backup);
    std::filesystem::remove(journal);
    std::filesystem::remove_all(bin);
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // With rollback forbidden by signed policy the failing replacement stays
  // in place and the marker names the policy.
  {
    auto const crashing = workspace / "crashing.AppImage";
    write_executable(crashing, "#!/bin/sh\nexit 1\n");
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = sha256_of(crashing);
    options.settle_seconds = 1;
    options.rollback_allowed = false;
    auto const child = launch_from_child(crashing, old_appimage, options, 10, 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "replacement-unhealthy-rollback-forbidden");
    assert(read_text(old_appimage) == "#!/bin/sh\nexit 1\n");
  }

  // A prior no-rollback failure is unresolved. A new transaction must not
  // discard its original backup, overwrite the journal, or silently restore it.
  {
    auto const backup = std::filesystem::path(old_appimage.string() + ".rivet-backup");
    auto const journal = journal_for(old_appimage);
    auto const previous_journal = read_text(journal);
    auto const previous_target = read_text(old_appimage);
    assert(!previous_journal.empty());
    assert(read_text(backup) == old_payload);
    AppImageHandoffOptions options;
    options.version = "3.0.0";
    options.artifact_sha256 = digest;
    auto const child = launch_from_child(new_appimage, old_appimage, options, 10, 0);
    assert(wait_for_outcome(child, old_appimage, 30).failure == "recovery-required");
    assert(read_text(backup) == old_payload);
    assert(read_text(journal) == previous_journal);
    assert(read_text(old_appimage) == previous_target);
    // Test fixture reset only; production must use explicit recovery.
    std::filesystem::remove(backup);
    std::filesystem::remove(journal);
  }

  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // A candidate that does not match its signed digest fails closed before
  // anything moves.
  {
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = std::string(64, '0');
    options.settle_seconds = 1;
    auto const child = launch_from_child(new_appimage, old_appimage, options, 10, 0);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "candidate-mismatch");
    assert(read_text(old_appimage) == old_payload);
  }

  // Reset the intentionally failed transaction before the independent test.
  std::filesystem::remove(journal_for(old_appimage));
  scratch_workspace();
  write_executable(old_appimage, old_payload);
  write_executable(new_appimage, replacement_payload);

  // A launching process that misses its exit window is reported for the
  // next launch instead of letting the helper race a live application.
  {
    AppImageHandoffOptions options;
    options.version = "2.0.0";
    options.artifact_sha256 = digest;
    options.settle_seconds = 1;
    auto const child = launch_from_child(new_appimage, old_appimage, options, 1, 5);
    auto const outcome = wait_for_outcome(child, old_appimage, 30);
    assert(outcome.failure == "process-exit-timeout");
    assert(read_text(old_appimage) == old_payload);
  }

  scratch_workspace();
  std::filesystem::remove_all(workspace);

  return 0;
}
