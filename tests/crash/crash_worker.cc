#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "crash_protocol.h"
#include "db/db_impl.h"
#include "lsmkv/db.h"

namespace lsmkv::test::crash {
namespace {

constexpr int kChannel = STDIN_FILENO;

bool Receive(Message& message) noexcept {
  std::size_t read = 0;
  while (read < message.size()) {
    const auto size =
        ::recv(kChannel, message.data() + read, message.size() - read, 0);
    if (size < 0 && errno == EINTR) continue;
    if (size <= 0) return false;
    read += static_cast<std::size_t>(size);
  }
  return true;
}

[[noreturn]] void Park(Event event, SyncResult sync) noexcept {
  if (!Send(kChannel, MakeMessage(event, 3, sync))) ::_exit(4);
  Message unused{};
  // The parent keeps the channel open until it has killed and waited for us.
  // If it disconnects, exit without unwinding the live DB.
  (void)Receive(unused);
  ::_exit(5);
}

struct Control {
  Point point;
  bool armed = false;
  unsigned appends = 0;
  unsigned sync_calls = 0;
  bool sync_ok = false;
  bool injected_append_error = false;

  SyncResult ObservedSync() const noexcept {
    if (sync_calls == 0) return SyncResult::kNone;
    if (sync_calls != 1) return SyncResult::kMultiple;
    return sync_ok ? SyncResult::kSucceeded : SyncResult::kFailed;
  }

  void BeginWrite(bool observe_appends) noexcept {
    armed = observe_appends;
    appends = 0;
    sync_calls = 0;
    sync_ok = false;
    injected_append_error = false;
  }
};

class ObservedFile final : public WritableFile {
 public:
  ObservedFile(std::unique_ptr<WritableFile> file, Control& control)
      : file_(std::move(file)), control_(control) {}

  Status Append(Slice bytes) override {
    if (!control_.armed) return file_->Append(bytes);
    const auto call = ++control_.appends;
    const auto point = control_.point;
    if (point == Point::kBeforeHeader && call == 1)
      Park(Event::kParked, control_.ObservedSync());

    if ((point == Point::kPartialHeader && call == 1) ||
        (point == Point::kPartialPayload && call == 2)) {
      if (bytes.size() <= 3)
        return Status::IOError("fixture did not reach the expected fragment");
      auto status = file_->Append(Slice(bytes.data(), 3));
      if (status.ok()) Park(Event::kParked, control_.ObservedSync());
      return status;
    }

    auto status = file_->Append(bytes);
    if (!status.ok()) return status;
    if ((point == Point::kAfterHeader && call == 1) ||
        (point == Point::kFragmented && call == 3) ||
        (point == Point::kCompleteAppend && call == 2)) {
      Park(Event::kParked, control_.ObservedSync());
    }
    if (point == Point::kFailedComplete && call == 2) {
      control_.injected_append_error = true;
      return Status::IOError("injected failure after complete append");
    }
    return Status::OK();
  }

  Status ReadAt(std::uint64_t offset, char* scratch, std::size_t size,
                std::size_t& read) const override {
    return file_->ReadAt(offset, scratch, size, read);
  }
  Status Size(std::uint64_t& size) const override { return file_->Size(size); }
  Status Sync() override {
    ++control_.sync_calls;
    auto status = file_->Sync();
    control_.sync_ok = status.ok();
    return status;
  }
  Status Truncate(std::uint64_t size) override { return file_->Truncate(size); }
  Status Close() override { return file_->Close(); }

 private:
  std::unique_ptr<WritableFile> file_;
  Control& control_;
};

class ObservedEnv final : public Env {
 public:
  explicit ObservedEnv(Control& control) : control_(control) {}
  Status NewWritableFile(const std::string& path, WriteMode mode,
                         std::unique_ptr<WritableFile>& output) override {
    std::unique_ptr<WritableFile> file;
    auto status = inner_.NewWritableFile(path, mode, file);
    if (status.ok())
      output = std::make_unique<ObservedFile>(std::move(file), control_);
    return status;
  }
  Status NewRandomAccessFile(const std::string& path,
                             std::unique_ptr<RandomAccessFile>& file) override {
    return inner_.NewRandomAccessFile(path, file);
  }
  Status CreateDir(const std::string& path) override {
    return inner_.CreateDir(path);
  }
  Status SyncDir(const std::string& path) override {
    return inner_.SyncDir(path);
  }
  Status Rename(const std::string& from, const std::string& to) override {
    return inner_.Rename(from, to);
  }
  Status DeleteFile(const std::string& path) override {
    return inner_.DeleteFile(path);
  }
  Status GetChildren(const std::string& path,
                     std::vector<std::string>& names) override {
    return inner_.GetChildren(path, names);
  }
  Status LockFile(const std::string& path, std::unique_ptr<FileLock>& lock,
                  bool* created) override {
    return inner_.LockFile(path, lock, created);
  }

 private:
  Env& inner_ = *Env::Default();
  Control& control_;
};

void Observe(void* argument, DBHooks::Stage stage, std::size_t count) noexcept {
  const auto& control = *static_cast<const Control*>(argument);
  if (!control.armed) return;
  using Stage = DBHooks::Stage;
  const auto point = control.point;
  if ((point == Point::kBeforePrepare && stage == Stage::kBeforePrepare) ||
      (point == Point::kAfterPrepare && stage == Stage::kBeforeAppend) ||
      (point == Point::kBeforeSync && stage == Stage::kBeforeSync) ||
      ((point == Point::kAfterSync || point == Point::kFragmentedAfterSync) &&
       stage == Stage::kAfterSync) ||
      (point == Point::kPartialLink && stage == Stage::kLinked && count == 1) ||
      (point == Point::kBeforeCommit && stage == Stage::kBeforeCommit) ||
      (point == Point::kAfterCommit && stage == Stage::kAfterCommit)) {
    Park(Event::kParked, control.ObservedSync());
  }
}

bool DuringPreparation(void* argument, MemTable::PrepareStage stage,
                       std::size_t index) noexcept {
  const auto& control = *static_cast<const Control*>(argument);
  if (control.armed && control.point == Point::kDuringPrepare &&
      stage == MemTable::PrepareStage::kNode && index == 1) {
    Park(Event::kParked, control.ObservedSync());
  }
  return false;
}

int Error(const Status& status, std::uint8_t id, SyncResult sync) {
  std::cerr << "Worker batch " << unsigned(id) << " " << status.ToString()
            << '\n';
  (void)Send(kChannel, MakeMessage(Event::kError, id, sync));
  return 2;
}

int Run(const char* path, Point point) {
  if (!SuppressSigpipe(kChannel)) return 2;
  Control control{point};
  ObservedEnv env(control);
  Options options;
  options.env = &env;
  std::unique_ptr<DB> db;
  const auto open = DBTestAccess::OpenM1(options, path, &db);
  if (!open.ok()) return Error(open, 0, control.ObservedSync());
  DBHooks hooks;
  hooks.context = &control;
  hooks.observe = Observe;
  hooks.fail_preparation = DuringPreparation;
  DBTestAccess::SetHooks(*db, hooks);
  if (!Send(kChannel, MakeMessage(Event::kReady, 0, control.ObservedSync())))
    return 2;

  for (const auto& plan : Plan(IsFragmented(point))) {
    if (plan.id == 4) break;
    Message request{};
    if (!Receive(request) || request != MakeMessage(Event::kSubmit, plan.id)) {
      return 3;
    }
    control.BeginWrite(plan.id == 3);
    WriteBatch batch;
    for (const auto& op : plan.mutations) {
      if (op.put)
        batch.Put(Slice(op.key), Slice(op.value));
      else
        batch.Delete(Slice(op.key));
    }
    const auto written = db->Write({plan.sync}, &batch);
    if (!written.ok()) {
      if (control.armed && point == Point::kFailedComplete &&
          written.IsIOError() && control.injected_append_error) {
        Park(Event::kFailed, control.ObservedSync());
      }
      return Error(written, plan.id, control.ObservedSync());
    }
    if (control.armed) {
      if (point == Point::kAfterAck) Park(Event::kAck, control.ObservedSync());
      return Error(Status::Corruption("requested checkpoint was not reached"),
                   plan.id, control.ObservedSync());
    }
    if (!Send(kChannel,
              MakeMessage(Event::kAck, plan.id, control.ObservedSync())))
      return 2;
  }
  return 3;
}

}  // namespace
}  // namespace lsmkv::test::crash

int main(int argc, char** argv) {
  using namespace lsmkv::test::crash;
  if (argc != 3) return 1;
  for (const auto& scenario : kScenarios) {
    if (std::string_view(argv[2]) == scenario.name)
      return Run(argv[1], scenario.point);
  }
  return 1;
}
