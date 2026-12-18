#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <string_view>

#include "crash_protocol.h"
#include "m2_fixture.h"
#include "m2_observed_env.h"

namespace lsmkv::test::crash {
namespace {

using Stage = m2::LifecycleHooks::Stage;

struct Command {
  std::string mode, operation, file, side;
  unsigned occurrence = 1;
};

Command Parse(const std::string& argument) {
  std::vector<std::string> fields;
  std::size_t offset = 0;
  for (;;) {
    const auto bar = argument.find(':', offset);
    fields.push_back(argument.substr(offset, bar - offset));
    if (bar == std::string::npos) break;
    offset = bar + 1;
  }
  if (fields.size() != 5) throw std::invalid_argument("missing command fields");
  return {fields[0], fields[1], fields[2], fields[4],
          static_cast<unsigned>(std::stoul(fields[3]))};
}

std::string_view Basename(const std::string& path) {
  std::string_view name(path);
  return name.substr(name.find_last_of('/') + 1);
}

const char* Name(IoKind kind) {
  switch (kind) {
    case IoKind::kOpen:
      return "open";
    case IoKind::kRead:
      return "read";
    case IoKind::kCreate:
      return "create";
    case IoKind::kReplace:
      return "replace";
    case IoKind::kAppend:
      return "append";
    case IoKind::kSync:
      return "sync";
    case IoKind::kClose:
      return "close";
    case IoKind::kTruncate:
      return "truncate";
    case IoKind::kMkdir:
      return "mkdir";
    case IoKind::kSyncDir:
      return "dir";
    case IoKind::kRename:
      return "rename";
    case IoKind::kUnlink:
      return "unlink";
    case IoKind::kList:
      return "list";
    case IoKind::kLock:
      return "lock";
  }
  return "";
}

class Control {
 public:
  explicit Control(Command command) : command_(std::move(command)) {}

  void Arm() {
    const std::lock_guard<std::mutex> guard(mu_);
    armed_ = true;
  }

  void SendEvent(Event event, unsigned id) noexcept {
    const std::lock_guard<std::mutex> guard(channel_);
    if (!Send(STDIN_FILENO, MakeMessage(event, static_cast<std::uint8_t>(id))))
      ::_exit(40);
  }

  [[noreturn]] void Park() noexcept {
    SendEvent(Event::kParked, command_.occurrence);
    // A disconnect also ends without unwinding the live handle.
    char unused = 0;
    while (::read(STDIN_FILENO, &unused, 1) < 0 && errno == EINTR) {
    }
    ::_exit(41);
  }

  Effect Observe(const Io& event, bool after) {
    if (command_.operation != Name(event.kind) ||
        (command_.file != "*" && command_.file != Basename(event.path)))
      return {};
    bool hit = false;
    {
      const std::lock_guard<std::mutex> guard(mu_);
      if (!armed_) return {};
      auto& visits = after ? after_ : before_;
      hit = ++visits == command_.occurrence;
    }
    if (!hit) return {};
    if (command_.side == "prefix") {
      if (!after) return {Effect::Kind::kShort, 3};
      Park();
    }
    if (after == (command_.side == "after")) Park();
    return {};
  }

  static void Hook(void* context, Stage stage, std::size_t) noexcept {
    auto& control = *static_cast<Control*>(context);
    const char* name = "";
    switch (stage) {
      case Stage::kPrepared:
        name = "prepared";
        break;
      case Stage::kLinked:
        name = "linked";
        break;
      case Stage::kBeforeCommit:
        name = "commit";
        break;
      case Stage::kRotated:
        name = "rotated";
        break;
      case Stage::kBeforeBuild:
        name = "beforebuild";
        break;
      case Stage::kBeforeInstall:
        name = "beforeinstall";
        break;
      case Stage::kInstalled:
        name = "installed";
        break;
      default:
        return;
    }
    if (control.command_.operation != name) return;
    bool hit = false;
    {
      const std::lock_guard<std::mutex> guard(control.mu_);
      hit = control.armed_ && ++control.hooks_ == control.command_.occurrence;
    }
    if (hit) control.Park();
  }

 private:
  const Command command_;
  std::mutex mu_, channel_;
  bool armed_ = false;
  unsigned before_ = 0, after_ = 0, hooks_ = 0;
};

void Check(const Status& status) {
  if (status.ok()) return;
  std::cerr << status.ToString() << '\n';
  ::_exit(42);
}

void Start(const std::string& path, const Command& command) {
  if (command.mode == "legacy") {
    Check(m2fixture::Legacy(path));
    return;
  }
  if (command.mode == "verify" || command.mode == "verifywide") {
    Options options;
    options.create_if_missing = false;
    options.paranoid_checks = command.side == "strict";
    std::unique_ptr<m2::RecoveredDB> db;
    Check(m2::RecoveredDB::Open(options, path, db));
    Check(command.mode == "verifywide"
              ? m2fixture::CheckLargeHistory(*db)
              : m2fixture::CheckHistory(*db, command.occurrence));
    if (!Send(STDIN_FILENO,
              MakeMessage(Event::kReady,
                          static_cast<std::uint8_t>(command.occurrence))))
      ::_exit(41);
    return;
  }

  Control control(command);
  if (command.mode == "public") {
    std::unique_ptr<DB> db;
    Check(DB::Open({}, path, &db));
    control.SendEvent(Event::kReady, 0);
    for (unsigned i = 1; i <= 3; ++i) {
      auto batch = m2fixture::Encode(m2fixture::Batch(i));
      Check(db->Write({i != 2}, &batch));
      control.SendEvent(Event::kAck, i);
    }
    control.Park();
  }
  ObservedEnv env(*Env::Default(), [&](const Io& event, bool after) {
    return control.Observe(event, after);
  });
  Options options;
  options.env = &env;
  std::unique_ptr<m2::RecoveredDB> db;
  const m2::LifecycleHooks hooks{Control::Hook, nullptr, &control};

  if (command.mode == "adopt" || command.mode == "recover") {
    options.create_if_missing = false;
    control.Arm();
    Check(m2::RecoveredDB::OpenLive(options, path, db, hooks));
    return;
  }

  if (command.mode == "flush") options.write_buffer_size = 1;
  if (command.mode == "wide") options.write_buffer_size = 256U << 20;
  Check(m2::RecoveredDB::OpenLive(options, path, db, hooks));
  control.SendEvent(Event::kReady, 0);
  if (command.mode == "flush") {
    control.Arm();
    auto batch = m2fixture::Encode(m2fixture::Batch(1));
    Check(db->Write({true}, batch));
    control.SendEvent(Event::kAck, 1);
    Check(db->WaitForFlush(m2fixture::kFirst));
  } else if (command.mode == "wide") {
    control.Arm();
    for (unsigned i = 1; i <= 5; ++i) {
      const auto bytes = m2fixture::LargeValue(i);
      Check(db->Put({}, Slice("large"), Slice(bytes)));
      control.SendEvent(Event::kAck, i);
    }
    Check(db->WaitForFlush(5));
  } else if (command.mode == "write" || command.mode == "async") {
    for (unsigned i = 1; i <= 3; ++i) {
      if (i == 3) control.Arm();
      const auto batch = m2fixture::Encode(m2fixture::Batch(i));
      Check(db->Write({i == 1 || (i == 3 && command.mode == "write")}, batch));
      control.SendEvent(Event::kAck, i);
    }
  } else {
    ::_exit(43);
  }
  if (command.operation == "ack") control.Park();
  // A successful process exit without reaching a selected point is a failure.
}
}  // namespace
}  // namespace lsmkv::test::crash

int main(int argc, char** argv) try {
  if (argc != 3 || !lsmkv::test::crash::SuppressSigpipe(STDIN_FILENO))
    return 39;
  lsmkv::test::crash::Start(argv[1], lsmkv::test::crash::Parse(argv[2]));
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 44;
}
