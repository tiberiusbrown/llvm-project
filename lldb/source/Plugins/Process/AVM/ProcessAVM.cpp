//===-- ProcessAVM.cpp - Embedded AVM interpreter process ----------------===//

#include "AvmEmulator.h"
#include "AvmHost.h"
#include "AvmProfile.h"
#include "lldb/Core/Module.h"
#include "lldb/Core/PluginManager.h"
#include "lldb/Core/Debugger.h"
#include "lldb/Interpreter/CommandInterpreter.h"
#include "lldb/Interpreter/CommandObject.h"
#include "lldb/Interpreter/CommandReturnObject.h"
#include "lldb/Breakpoint/BreakpointSite.h"
#include "lldb/Breakpoint/Breakpoint.h"
#include "lldb/Breakpoint/BreakpointList.h"
#include "lldb/Breakpoint/BreakpointLocation.h"
#include "lldb/Breakpoint/BreakpointOptions.h"
#include "lldb/Breakpoint/Watchpoint.h"
#include "lldb/Symbol/ObjectFile.h"
#include "lldb/Target/Process.h"
#include "lldb/Target/RegisterContext.h"
#include "lldb/Target/StackFrame.h"
#include "lldb/Target/StopInfo.h"
#include "lldb/Target/Target.h"
#include "lldb/Target/PathMappingList.h"
#include "lldb/Target/Thread.h"
#include "lldb/Target/ThreadList.h"
#include "lldb/Target/Unwind.h"
#include "lldb/Utility/RegisterValue.h"
#include "lldb/Utility/Stream.h"
#include "lldb/Utility/Args.h"
#include "llvm/ADT/StringExtras.h"
#include "llvm/Support/SHA256.h"
#include "llvm/Support/JSON.h"
#include "llvm/Support/Error.h"
#include "llvm/Support/Program.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/FormatVariadic.h"
#include "llvm/TargetParser/Triple.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cinttypes>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <mutex>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <vector>

using namespace lldb;
using namespace lldb_private;
namespace fs = std::filesystem;

namespace {
class ProcessAVM;

class RegisterContextAVM final : public RegisterContext {
public:
  explicit RegisterContextAVM(Thread &thread) : RegisterContext(thread, 0) {}
  void InvalidateAllRegisters() override {}
  size_t GetRegisterCount() override { return 15; }
  const RegisterInfo *GetRegisterInfoAtIndex(size_t index) override;
  size_t GetRegisterSetCount() override { return 1; }
  const RegisterSet *GetRegisterSet(size_t index) override;
  bool ReadRegister(const RegisterInfo *info, RegisterValue &value) override;
  bool WriteRegister(const RegisterInfo *, const RegisterValue &) override;
};

class ThreadAVM final : public Thread {
public:
  explicit ThreadAVM(Process &process) : Thread(process, 1) {}
  ~ThreadAVM() override { DestroyThread(); }
  void RefreshStateAfterStop() override {
    if (m_context)
      m_context->InvalidateIfNeeded(true);
  }
  RegisterContextSP GetRegisterContext() override {
    if (!m_context)
      m_context = std::make_shared<RegisterContextAVM>(*this);
    return m_context;
  }
  RegisterContextSP CreateRegisterContextForFrame(StackFrame *frame) override {
    if (frame && frame->GetConcreteFrameIndex())
      return GetUnwinder().CreateRegisterContextForFrame(frame);
    return GetRegisterContext();
  }
  bool CalculateStopInfo() override;
private:
  RegisterContextSP m_context;
};

class ProcessAVM final : public Process {
public:
  ProcessAVM(TargetSP target, ListenerSP listener)
      : Process(std::move(target), std::move(listener)) {
    // LLDB may interpret expression IR on the host, but cannot execute
    // generated code or function calls in the AVM guest.
    SetCanRunCode(false);
  }
  ~ProcessAVM() override {
    m_emulator.interrupt();
    if (m_worker.joinable())
      m_worker.join();
    RemoveTemporaryImage();
    Finalize(true);
  }

  static void Initialize() {
    static llvm::once_flag once;
    llvm::call_once(once, [] {
      PluginManager::RegisterPlugin("avm", "Embedded AVM interpreter",
                                    CreateInstance, DebuggerInitialize);
    });
  }
  static void Terminate() { PluginManager::UnregisterPlugin(CreateInstance); }
  static void DebuggerInitialize(Debugger &debugger);
  static ProcessSP CreateInstance(TargetSP target, ListenerSP listener,
                                  const FileSpec *crash_file, bool) {
    if (crash_file)
      return {};
    return std::make_shared<ProcessAVM>(std::move(target), std::move(listener));
  }
  static llvm::StringRef GetPluginNameStatic() { return "avm"; }
  llvm::StringRef GetPluginName() override { return GetPluginNameStatic(); }
  bool CanDebug(TargetSP target, bool explicitly_selected) override {
    if (explicitly_selected)
      return true;
    Module *module = target->GetExecutableModulePointer();
    return module && module->GetObjectFile() &&
           module->GetObjectFile()->GetArchitecture().GetMachine() ==
               llvm::Triple::avm;
  }

  Status DoLaunch(Module *module, ProcessLaunchInfo &) override;
  void DidLaunch() override {
    // Section load addresses are established by DoLaunch. Rebind locations
    // once LLDB has consumed the initial stop, including numeric-address
    // breakpoints that had no section before the process was launched.
    for (bool internal : {false, true})
      for (auto const &breakpoint : GetTarget().GetBreakpointList(internal).Breakpoints())
        if (breakpoint->IsEnabled())
          for (size_t i = 0; i < breakpoint->GetNumLocations(); ++i)
            if (BreakpointLocationSP location = breakpoint->GetLocationAtIndex(i);
                location && location->IsEnabled())
              llvm::consumeError(location->ResolveBreakpointSite());
  }
  Status DoResume(RunDirection direction) override;
  Status DoHalt(bool &caused_stop) override {
    m_emulator.interrupt();
    caused_stop = true;
    return {};
  }
  Status DoDestroy() override {
    m_emulator.interrupt();
    if (m_worker.joinable())
      m_worker.join();
    RemoveTemporaryImage();
    SetPrivateState(eStateExited);
    return {};
  }
  bool DestroyRequiresHalt() override { return false; }
  void RefreshStateAfterStop() override {
    if (m_thread)
      m_thread->RefreshStateAfterStop();
  }
  bool DoUpdateThreadList(ThreadList &, ThreadList &updated) override {
    if (!m_thread)
      m_thread = std::make_shared<ThreadAVM>(*this);
    updated.AddThread(m_thread);
    return true;
  }
  size_t DoReadMemory(const ProcessAddress &process_addr, void *out, size_t size,
                      Status &error) override;
  size_t DoWriteMemory(addr_t address, const void *bytes, size_t size,
                       Status &error) override;
  // LLDB flushes delayed site changes when it resumes the process. The avm
  // run-for and replay commands run the emulator without an LLDB resume, so
  // every change must reach the emulator immediately.
  bool ShouldUseDelayedBreakpoints() const override { return false; }
  Status EnableBreakpointSite(BreakpointSite *site) override {
    try {
      auto guard = LockEmulator();
      if (site->HardwareRequired())
        return Status::FromErrorString("AVM hardware breakpoints are unsupported");
      m_emulator.add_breakpoint(site->GetLoadAddress());
      // The emulator implements the breakpoint; guest memory is not patched.
      // LLDB only asks to disable a site that is marked enabled.
      site->SetType(BreakpointSite::eExternal);
      SetBreakpointSiteEnabled(*site);
      return {};
    } catch (const std::exception &error) {
      return Status::FromErrorString(error.what());
    }
  }
  Status DisableBreakpointSite(BreakpointSite *site) override {
    try {
      auto guard = LockEmulator();
      m_emulator.remove_breakpoint(site->GetLoadAddress());
      SetBreakpointSiteEnabled(*site, false);
      return {};
    } catch (const std::exception &error) {
      return Status::FromErrorString(error.what());
    }
  }
  std::optional<uint32_t> GetWatchpointSlotCount() override { return 1024; }
  Status EnableWatchpoint(WatchpointSP watchpoint, bool notify = true) override {
    try {
      auto guard = LockEmulator();
      m_emulator.add_watchpoint(watchpoint->GetID(),
                                uint16_t(watchpoint->GetLoadAddress()),
                                watchpoint->GetByteSize(),
                                watchpoint->WatchpointRead(),
                                watchpoint->WatchpointWrite() ||
                                    watchpoint->WatchpointModify());
      watchpoint->SetEnabled(true, notify);
      return {};
    } catch (const std::exception &error) {
      return Status::FromErrorString(error.what());
    }
  }
  Status DisableWatchpoint(WatchpointSP watchpoint, bool notify = true) override {
    try {
      auto guard = LockEmulator();
      m_emulator.remove_watchpoint(watchpoint->GetID());
      watchpoint->SetEnabled(false, notify);
      return {};
    } catch (const std::exception &error) {
      return Status::FromErrorString(error.what());
    }
  }
  std::unique_lock<std::recursive_mutex> LockEmulator() {
    std::unique_lock<std::recursive_mutex> guard(m_emulator_mutex,
                                                  std::try_to_lock);
    if (!guard.owns_lock() || GetState() == eStateRunning)
      throw std::runtime_error("AVM emulator is running; interrupt it first");
    return guard;
  }
  avm_debug::Snapshot Snapshot() {
    auto guard = LockEmulator();
    return m_emulator.snapshot();
  }
  void WriteRegister(unsigned number, uint64_t value) {
    auto guard = LockEmulator();
    m_emulator.write_register(number, value);
    m_mod_id.BumpMemoryID();
    m_memory_cache.Clear();
    if (m_thread)
      m_thread->ClearStackFrames();
  }
  size_t ProgramSize() const { return m_emulator.program_size(); }
  bool HasBreakpointConditions() {
    for (auto const &breakpoint : GetTarget().GetBreakpointList().Breakpoints())
      if (breakpoint->IsEnabled())
        for (size_t i = 0; i < breakpoint->GetNumLocations(); ++i)
          if (BreakpointLocationSP location = breakpoint->GetLocationAtIndex(i);
              location && location->IsEnabled() &&
              location->GetOptionsSpecifyingKind(
                  BreakpointOptions::eCondition).GetCondition())
            return true;
    return false;
  }
  avm_debug::Stop RunFor(uint64_t cycles) {
    if (HasBreakpointConditions())
      throw std::invalid_argument(
          "AVM run-for cannot evaluate breakpoint conditions; use continue");
    // AVM commands execute synchronously while LLDB's command interpreter is
    // stopped. Publishing a transient running event here races the next
    // command with LLDB's private-state event thread.
    avm_debug::Stop stopped = m_emulator.run_for(cycles);
    {
      std::lock_guard<std::mutex> lock(m_stop_mutex);
      m_stop = stopped;
    }
    m_mod_id.BumpStopID();
    m_mod_id.BumpMemoryID();
    m_memory_cache.Clear();
    if (m_thread) {
      m_thread->Flush();
      m_thread->RefreshStateAfterStop();
      m_thread->CalculateStopInfo();
    }
    return stopped;
  }
  void SetButtons(uint8_t pressed) { m_emulator.set_buttons(pressed); }
  uint8_t Buttons() const { return m_emulator.buttons(); }
  void SetRealtime(bool enabled) { m_emulator.set_realtime(enabled); }
  bool Realtime() const { return m_emulator.realtime(); }
  uint64_t EntryCycle() const { return m_emulator.entry_cycle(); }
  void ProfileStart(bool native) {
    m_emulator.profile_start(native);
    m_profile.reset();
  }
  avm_debug::ProfileSnapshot ProfileStatus() const {
    return m_emulator.profile_snapshot();
  }
  avm_debug::ProfileSnapshot ProfileStop() {
    avm_debug::Stop stopped = LastStop();
    auto snapshot = m_emulator.profile_stop(stopped, true);
    auto pixels = m_emulator.visible_pixels();
    std::string bytes(reinterpret_cast<char const*>(pixels.data()), pixels.size());
    m_profile = avm_debug::make_profile(
        snapshot, m_emulator.profile_identity(), 0, m_replay_hash,
        avm_debug::hash_bytes(bytes));
    return snapshot;
  }
  avm_debug::ProfileDocument SavedProfile() const {
    if (!m_profile)
      throw std::runtime_error("no stopped AVM profile to save or report");
    return *m_profile;
  }
  fs::path const& ElfPath() const { return m_elf; }
  fs::path InterpreterElfPath() const {
    return avm_debug::runtime_paths("avm-lldb").interpreter_elf;
  }
  fs::path InterpreterHexPath() const {
    return avm_debug::runtime_paths("avm-lldb").firmware;
  }
  void SetReplayHash(std::string value) { m_replay_hash = std::move(value); }
  avm_debug::ReplayIdentity const &ReplayIdentity() const {
    return m_emulator.replay_identity();
  }
  std::vector<avm_debug::TimedButtons> const &ButtonHistory() const {
    return m_emulator.button_history();
  }
  size_t PendingEvents() const { return m_emulator.pending_events(); }
  void ScheduleButtons(std::vector<avm_debug::TimedButtons> events) {
    m_emulator.schedule_buttons(std::move(events));
  }
  void ClearEvents() { m_emulator.clear_scheduled_buttons(); }
  void SetReplayFinalCycle(uint64_t cycle) { m_replay_final_cycle = cycle; }
  uint64_t ReplayFinalCycle() const { return m_replay_final_cycle; }
  void SetReplayPaused(bool paused) { m_replay_paused = paused; }
  bool ReplayPaused() const { return m_replay_paused; }
  std::vector<uint8_t> Capture(llvm::StringRef mode) const {
    if (mode == "visible") return m_emulator.visible_pixels();
    std::vector<uint8_t> pages = mode == "logical"
        ? m_emulator.logical_framebuffer()
        : m_emulator.controller_ram();
    std::vector<uint8_t> pixels(128 * 64);
    for (unsigned y = 0; y < 64; ++y)
      for (unsigned x = 0; x < 128; ++x)
        pixels[y * 128 + x] =
            (pages[(y / 8) * 128 + x] & (1u << (y % 8))) ? 255 : 0;
    return pixels;
  }
  avm_debug::Stop LastStop() const {
    std::lock_guard<std::mutex> lock(m_stop_mutex);
    return m_stop;
  }
private:
  void RemoveTemporaryImage() {
    if (!m_image.empty()) {
      std::error_code ignored;
      fs::remove(m_image, ignored);
      m_image.clear();
    }
  }
  avm_debug::Emulator m_emulator;
  std::shared_ptr<ThreadAVM> m_thread;
  std::thread m_worker;
  fs::path m_image;
  fs::path m_elf;
  std::optional<avm_debug::ProfileDocument> m_profile;
  std::string m_replay_hash = avm_debug::hash_bytes("");
  std::recursive_mutex m_emulator_mutex;
  mutable std::mutex m_stop_mutex;
  avm_debug::Stop m_stop;
  uint64_t m_replay_final_cycle = 0;
  bool m_replay_paused = false;
};

static uint8_t buttonMask(llvm::StringRef name) {
  std::string upper = name.upper();
  if (upper == "UP") return avm_debug::Up;
  if (upper == "RIGHT") return avm_debug::Right;
  if (upper == "LEFT") return avm_debug::Left;
  if (upper == "DOWN") return avm_debug::Down;
  if (upper == "A") return avm_debug::A;
  if (upper == "B") return avm_debug::B;
  throw std::invalid_argument("unknown AVM button: " + name.str());
}

static uint64_t durationCycles(llvm::StringRef text) {
  return avm_debug::duration_cycles(text.str());
}

static uint64_t unsignedArgument(llvm::StringRef text, const char *name) {
  uint64_t value = 0;
  if (text.empty() || text.getAsInteger(0, value))
    throw std::invalid_argument(std::string("invalid ") + name);
  return value;
}

static const char *stopName(avm_debug::StopReason reason) {
  switch (reason) {
  case avm_debug::StopReason::Entry: return "entry";
  case avm_debug::StopReason::Breakpoint: return "breakpoint";
  case avm_debug::StopReason::Watchpoint: return "watchpoint";
  case avm_debug::StopReason::DebugBreak: return "debug_break";
  case avm_debug::StopReason::Step: return "step";
  case avm_debug::StopReason::Deadline: return "deadline";
  case avm_debug::StopReason::Fault: return "fault";
  case avm_debug::StopReason::Interrupt: return "interrupt";
  }
  return "unknown";
}

static void emitStopJSON(Stream &out, avm_debug::Stop const &stopped,
                         size_t pending_events,
                         std::optional<uint64_t> requested_cycles = std::nullopt) {
  out.Printf("{\"reason\":\"%s\",\"pc\":%u,\"cycles\":%" PRIu64,
             stopName(stopped.reason), stopped.state.pc, stopped.state.cycles);
  if (requested_cycles)
    out.Printf(",\"requested_cycles\":%" PRIu64, *requested_cycles);
  out.Printf(",\"requested_stop_cycle\":%" PRIu64
             ",\"pending_events\":%zu",
             stopped.requested_cycle, pending_events);
  if (stopped.access) {
    auto const &access = *stopped.access;
    out.Printf(",\"access\":{\"watchpoint\":%" PRIu64
               ",\"instruction_pc\":%u,\"address\":%u,\"value\":%u,"
               "\"cycle\":%" PRIu64 ",\"kind\":\"%s\"}",
               access.id, access.instruction_pc, access.address,
               access.value, access.cycle, access.write ? "write" : "read");
  }
  if (stopped.fault_cycle)
    out.Printf(",\"fault_cycle\":%" PRIu64, *stopped.fault_cycle);
  if (!stopped.detail.empty())
    out.Printf(",\"detail\":\"%s\"", stopped.detail.c_str());
  out.PutCString("}\n");
}

class AVMCommand final : public CommandObjectRaw {
public:
  explicit AVMCommand(CommandInterpreter &interpreter)
      : CommandObjectRaw(
            interpreter, "avm", "AVM emulator controls and JSON queries.",
            "avm time | stop | run-for <duration> | realtime on|off|status | "
            "watch read|write|readwrite <data-address> [size] | "
            "button press|release|set|status ... | replay load|run|status|abort|export ... | "
            "display save|capture <file.pgm> [--mode visible|logical|controller] | "
            "profile start|stop|status|save|report ...") {}

protected:
  void DoExecute(llvm::StringRef command, CommandReturnObject &result) override {
    Args args(command);
    ProcessSP process = GetTarget()->GetProcessSP();
    if (!process || process->GetPluginName() != "avm") {
      result.GetErrorStream().PutCString(
          "{\"ok\":false,\"error\":\"avm commands require a launched AVM process\"}\n");
      result.AppendError("avm commands require a launched AVM process");
      return;
    }
    auto &avm = static_cast<ProcessAVM &>(*process);
    auto arg = [&args](size_t index) -> llvm::StringRef {
      const char *value = args.GetArgumentAtIndex(index);
      return value ? llvm::StringRef(value) : llvm::StringRef();
    };
    try {
      llvm::StringRef action = arg(0);
      auto &out = result.GetOutputStream();
      if (action == "profile") {
        llvm::StringRef verb = arg(1);
        if (verb == "start") {
          if (!arg(2).empty() && arg(2) != "--native")
            throw std::invalid_argument("usage: avm profile start [--native]");
          auto guard = avm.LockEmulator();
          avm.ProfileStart(arg(2) == "--native");
          auto state = avm.ProfileStatus();
          out.Printf("{\"running\":true,\"start_cycle\":%" PRIu64
                     ",\"start_pc\":%u,\"native\":%s}\n",
                     state.start_cycle, state.start_pc,
                     state.native ? "true" : "false");
        } else if (verb == "stop") {
          auto guard = avm.LockEmulator();
          auto state = avm.ProfileStop();
          out.Printf("{\"running\":false,\"complete\":%s,"
                     "\"start_cycle\":%" PRIu64 ",\"end_cycle\":%" PRIu64
                     ",\"completed_cycles\":%" PRIu64
                     ",\"partial_cycles\":%" PRIu64 "}\n",
                     state.complete ? "true" : "false", state.start_cycle,
                     state.end_cycle, state.completed_cycles,
                     state.partial_cycles);
        } else if (verb == "status") {
          auto guard = avm.LockEmulator();
          auto state = avm.ProfileStatus();
          out.Printf("{\"running\":%s,\"complete\":%s,"
                     "\"start_cycle\":%" PRIu64 ",\"end_cycle\":%" PRIu64
                     ",\"completed_cycles\":%" PRIu64
                     ",\"partial_cycles\":%" PRIu64 "}\n",
                     state.running ? "true" : "false",
                     state.complete ? "true" : "false", state.start_cycle,
                     state.end_cycle, state.completed_cycles,
                     state.partial_cycles);
        } else if (verb == "save" || verb == "report") {
          if (verb == "save" && arg(2).empty())
            throw std::invalid_argument("usage: avm profile save <file.avmp>");
          size_t top = 20;
          if (verb == "report" && !arg(2).empty()) {
            if (arg(2) != "--top" || arg(3).empty())
              throw std::invalid_argument("usage: avm profile report [--top N]");
            uint64_t count = unsignedArgument(arg(3), "profile top count");
            if (!count || count > 100000)
              throw std::invalid_argument("invalid profile top count");
            top = size_t(count);
          }
          avm_debug::ProfileDocument profile;
          fs::path elf, interpreter_elf, interpreter_hex;
          {
            auto guard = avm.LockEmulator();
            profile = avm.SavedProfile();
            elf = avm.ElfPath();
            interpreter_elf = avm.InterpreterElfPath();
            interpreter_hex = avm.InterpreterHexPath();
          }
          avm_debug::SourceMaps maps;
          auto &path_map = GetTarget()->GetSourcePathMap();
          for (uint32_t i = 0; i < path_map.GetSize(); ++i) {
            std::string old_path, new_path;
            if (path_map.GetPathsAtIndex(i, old_path, new_path))
              maps.emplace_back(old_path, new_path);
          }
          avm_debug::symbolize_profile(profile, elf, maps);
          if (profile.window.native)
            avm_debug::symbolize_native(profile, interpreter_elf,
                                         interpreter_hex);
          if (verb == "save") {
            fs::path path(arg(2).str());
            avm_debug::write_profile(path, profile);
            llvm::json::Object saved;
            saved["saved"] = true;
            saved["path"] = fs::absolute(path).generic_string();
            saved["cycles"] = std::to_string(
                profile.window.end_cycle - profile.window.start_cycle);
            out.PutCString(llvm::formatv("{0}\n",
                llvm::json::Value(std::move(saved))).str().c_str());
          } else {
            std::ostringstream rendered;
            avm_debug::print_profile(rendered, profile, top);
            llvm::json::Object report;
            report["report"] = rendered.str();
            report["top"] = int64_t(top);
            out.PutCString(llvm::formatv("{0}\n",
                llvm::json::Value(std::move(report))).str().c_str());
          }
        } else {
          throw std::invalid_argument("usage: avm profile start|stop|status|save|report");
        }
        result.SetStatus(eReturnStatusSuccessFinishResult);
        return;
      }
      auto guard = avm.LockEmulator();
      if (action == "time") {
        auto state = avm.Snapshot();
        out.Printf("{\"cycles\":%" PRIu64 ",\"seconds_since_reset\":%.9f,"
                   "\"cycles_since_entry\":%" PRIu64 ","
                   "\"seconds_since_entry\":%.9f,\"pc\":%u}\n",
                   state.cycles, double(state.cycles) / 16000000.0,
                   state.cycles - avm.EntryCycle(),
                   double(state.cycles - avm.EntryCycle()) / 16000000.0,
                   state.pc);
      } else if (action == "stop") {
        emitStopJSON(out, avm.LastStop(), avm.PendingEvents());
      } else if (action == "run-for") {
        if (arg(1).empty())
          throw std::invalid_argument("usage: avm run-for <integer duration>s|ms|cycles");
        uint64_t requested = durationCycles(arg(1));
        auto stopped = avm.RunFor(requested);
        emitStopJSON(out, stopped, avm.PendingEvents(), requested);
      } else if (action == "realtime") {
        llvm::StringRef mode = arg(1);
        if (mode == "on") avm.SetRealtime(true);
        else if (mode == "off") avm.SetRealtime(false);
        else if (mode != "status")
          throw std::invalid_argument("usage: avm realtime on|off|status");
        out.Printf("{\"realtime\":%s}\n", avm.Realtime() ? "true" : "false");
      } else if (action == "watch") {
        llvm::StringRef verb = arg(1);
        if (verb == "delete") {
          uint64_t id = unsignedArgument(arg(2), "watchpoint id");
          if (id > UINT32_MAX || !GetTarget()->RemoveWatchpointByID(id))
            throw std::invalid_argument("unknown AVM watchpoint id");
          out.Printf("{\"deleted_watchpoint\":%" PRIu64 "}\n", id);
        } else {
          uint32_t kind = verb == "read" ? LLDB_WATCH_TYPE_READ
              : verb == "write" ? LLDB_WATCH_TYPE_WRITE
              : verb == "readwrite" ? LLDB_WATCH_TYPE_READ |
                                       LLDB_WATCH_TYPE_WRITE : 0;
          if (!kind)
            throw std::invalid_argument("usage: avm watch read|write|readwrite <data-address> [size]");
          uint64_t address = unsignedArgument(arg(2), "data address");
          uint64_t size = arg(3).empty() ? 1 : unsignedArgument(arg(3), "watch size");
          if (address < 0x100 || address >= 0xa00 || !size ||
              size > 0xa00 - address)
            throw std::invalid_argument("AVM watchpoint must be within data RAM 0x100-0x9ff");
          Status error;
          WatchpointSP watchpoint = GetTarget()->CreateWatchpoint(
              0x01000000 + address, size, nullptr, kind, error);
          if (!watchpoint)
            throw std::runtime_error(error.AsCString("cannot create AVM watchpoint"));
          out.Printf("{\"watchpoint\":%u,\"address\":%" PRIu64
                     ",\"size\":%" PRIu64 ",\"access\":\"%s\"}\n",
                     watchpoint->GetID(), address, size, verb.str().c_str());
        }
      } else if (action == "button") {
        llvm::StringRef verb = arg(1);
        uint8_t mask = avm.Buttons();
        if (verb == "status") {
          out.Printf("{\"pressed_mask\":%u}\n", unsigned(mask));
        } else if (verb == "press" || verb == "release" || verb == "set") {
          if (verb == "set") mask = 0;
          if (args.GetArgumentCount() < 3 && verb != "set")
            throw std::invalid_argument("button name required");
          for (size_t i = 2; i < args.GetArgumentCount(); ++i) {
            uint8_t bit = buttonMask(arg(i));
            if (verb == "release") mask &= ~bit;
            else mask |= bit;
          }
          avm.SetButtons(mask);
          out.Printf("{\"pressed_mask\":%u,\"cycle\":%" PRIu64 "}\n",
                     unsigned(mask), avm.Snapshot().cycles);
        } else {
          throw std::invalid_argument("usage: avm button press|release|set|status [UP RIGHT LEFT DOWN A B]");
        }
      } else if (action == "replay") {
        llvm::StringRef verb = arg(1);
        if (verb == "load") {
          if (arg(2).empty()) throw std::invalid_argument("replay file required");
          uint64_t start = avm.Snapshot().cycles;
          auto schedule = avm_debug::read_replay(arg(2).str(),
                                                 avm.ReplayIdentity(), start);
          uint64_t final_cycle = schedule.events.empty()
              ? start : schedule.events.back().cycle;
          avm.ScheduleButtons(std::move(schedule.events));
          avm.SetReplayHash(std::move(schedule.event_hash));
          avm.SetReplayFinalCycle(final_cycle);
          avm.SetReplayPaused(false);
          out.Printf("{\"loaded\":true,\"start_cycle\":%" PRIu64 ","
                     "\"end_cycle\":%" PRIu64 ",\"pending_events\":%zu}\n",
                     start, avm.ReplayFinalCycle(), avm.PendingEvents());
        } else if (verb == "abort") {
          avm.ClearEvents();
          avm.SetReplayHash(avm_debug::hash_bytes(""));
          avm.SetReplayFinalCycle(0);
          avm.SetReplayPaused(false);
          out.PutCString("{\"aborted\":true}\n");
        } else if (verb == "export") {
          if (arg(2).empty())
            throw std::invalid_argument("usage: avm replay export <file.json>");
          auto const &history = avm.ButtonHistory();
          if (history.empty())
            throw std::invalid_argument("no button events to export");
          fs::path path(arg(2).str());
          if (fs::exists(path))
            throw std::invalid_argument("replay export path already exists");
          llvm::json::Object identity;
          auto const &source = avm.ReplayIdentity();
          identity["elf_sha256"] = source.elf_sha256;
          identity["image_sha256"] = source.image_sha256;
          identity["interpreter_sha256"] = source.interpreter_sha256;
          identity["eeprom_sha256"] = source.eeprom_sha256;
          identity["fxsave_sha256"] = source.fxsave_sha256;
          identity["adc_seed"] = source.adc_seed;
          identity["adc_nondeterminism"] = source.adc_nondeterminism;
          identity["usb_bus_state"] = source.usb_bus_state;
          llvm::json::Array events;
          constexpr std::array<std::pair<uint8_t, const char *>, 6> names = {{
              {avm_debug::Up, "UP"}, {avm_debug::Right, "RIGHT"},
              {avm_debug::Left, "LEFT"}, {avm_debug::Down, "DOWN"},
              {avm_debug::A, "A"}, {avm_debug::B, "B"}}};
          uint64_t origin = history.front().cycle;
          for (auto const &event : history) {
            if (event.cycle - origin > INT64_MAX)
              throw std::overflow_error("replay export exceeds JSON cycle range");
            llvm::json::Array pressed;
            for (auto const &[bit, name] : names)
              if (event.pressed & bit)
                pressed.push_back(name);
            llvm::json::Object entry;
            entry["cycle"] = int64_t(event.cycle - origin);
            entry["pressed"] = std::move(pressed);
            events.push_back(std::move(entry));
          }
          llvm::json::Object document;
          document["version"] = 1;
          document["identity"] = std::move(identity);
          document["events"] = std::move(events);
          std::ofstream output(path, std::ios::binary);
          if (!output)
            throw std::runtime_error("cannot create replay export");
          output << llvm::formatv("{0:2}\n",
                                  llvm::json::Value(std::move(document))).str();
          output.close();
          if (!output)
            throw std::runtime_error("replay export write failed");
          out.Printf("{\"exported\":true,\"events\":%zu,\"path\":\"%s\"}\n",
                     history.size(), fs::absolute(path).generic_string().c_str());
        } else if (verb == "status") {
          out.Printf("{\"pending_events\":%zu,\"end_cycle\":%" PRIu64
                     ",\"paused\":%s}\n",
                     avm.PendingEvents(), avm.ReplayFinalCycle(),
                     avm.ReplayPaused() ? "true" : "false");
        } else if (verb == "run" || verb == "resume") {
          uint64_t now = avm.Snapshot().cycles;
          uint64_t end = avm.ReplayFinalCycle();
          if (!end) throw std::invalid_argument("no replay is loaded");
          if (verb == "run" && avm.ReplayPaused())
            throw std::invalid_argument("replay is paused; use avm replay resume");
          avm.SetReplayPaused(false);
          auto stopped = avm.RunFor(end > now ? end - now : 1);
          emitStopJSON(out, stopped, avm.PendingEvents());
        } else if (verb == "pause") {
          avm.SetReplayPaused(true);
          out.PutCString("{\"paused\":true}\n");
        } else {
          throw std::invalid_argument("usage: avm replay load|run|resume|pause|status|abort|export");
        }
      } else if (action == "display") {
        if ((arg(1) != "save" && arg(1) != "capture") || arg(2).empty())
          throw std::invalid_argument("usage: avm display save|capture <file.pgm> [--mode visible|logical|controller]");
        llvm::StringRef mode = "visible";
        if (arg(3) == "--mode") mode = arg(4);
        if (mode != "visible" && mode != "logical" && mode != "controller")
          throw std::invalid_argument("unknown AVM display mode");
        std::vector<uint8_t> pixels = avm.Capture(mode);
        fs::path path(arg(2).str());
        if (fs::exists(path)) throw std::invalid_argument("capture path already exists");
        std::ofstream image(path, std::ios::binary);
        if (!image) throw std::runtime_error("cannot create capture file");
        image << "P5\n128 64\n255\n";
        image.write(reinterpret_cast<char const *>(pixels.data()), pixels.size());
        image.close();
        if (!image) throw std::runtime_error("capture write failed");
        auto hash = llvm::SHA256::hash(llvm::ArrayRef<uint8_t>(pixels));
        out.Printf("{\"mode\":\"%s\",\"width\":128,\"height\":64,"
                   "\"pixel_format\":\"gray8\",\"cycle\":%" PRIu64 ","
                   "\"sha256\":\"%s\",\"path\":\"%s\"}\n",
                   mode.str().c_str(), avm.Snapshot().cycles,
                   llvm::toHex(llvm::ArrayRef<uint8_t>(hash), true).c_str(),
                   fs::absolute(path).generic_string().c_str());
      } else {
        throw std::invalid_argument("usage: avm time|stop|run-for|realtime|watch|button|replay|display");
      }
      result.SetStatus(eReturnStatusSuccessFinishResult);
    } catch (const std::exception &error) {
      llvm::json::Object failure;
      failure["ok"] = false;
      failure["error"] = error.what();
      result.GetErrorStream().PutCString(
          (llvm::formatv("{0}\n", llvm::json::Value(std::move(failure))).str())
              .c_str());
      result.AppendError(error.what());
    }
  }
};

void ProcessAVM::DebuggerInitialize(Debugger &debugger) {
  auto &interpreter = debugger.GetCommandInterpreter();
  interpreter.AddCommand("avm", std::make_shared<AVMCommand>(interpreter), true);
}

// The LLDB register number and DWARF number are deliberately the same.
// The four q registers alias adjacent 16-bit registers.
static constexpr const char *names[] = {
    "r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7",
    "sp", "pc", "cc", "q0", "q1", "q2", "q3"};
static RegisterInfo register_info[15];
static uint32_t register_indices[15];
static RegisterSet register_set;
static llvm::once_flag register_once;

void initializeRegisterInfo() {
  llvm::call_once(register_once, [] {
    uint32_t offset = 0;
    for (uint32_t i = 0; i < 15; ++i) {
      RegisterInfo &info = register_info[i];
      info.name = names[i];
      info.byte_size = i == 9 ? 3 : (i == 10 ? 1 : (i >= 11 ? 4 : 2));
      info.byte_offset = offset;
      info.encoding = eEncodingUint;
      info.format = eFormatHex;
      for (auto &kind : info.kinds)
        kind = LLDB_INVALID_REGNUM;
      info.kinds[eRegisterKindEHFrame] = i;
      info.kinds[eRegisterKindDWARF] = i;
      info.kinds[eRegisterKindLLDB] = i;
      if (i == 8)
        info.kinds[eRegisterKindGeneric] = LLDB_REGNUM_GENERIC_SP;
      else if (i == 9)
        info.kinds[eRegisterKindGeneric] = LLDB_REGNUM_GENERIC_PC;
      else if (i == 10)
        info.kinds[eRegisterKindGeneric] = LLDB_REGNUM_GENERIC_FLAGS;
      offset += info.byte_size;
      register_indices[i] = i;
    }
    register_set.name = "AVM Registers";
    register_set.short_name = "avm";
    register_set.num_registers = 15;
    register_set.registers = register_indices;
  });
}

const RegisterInfo *RegisterContextAVM::GetRegisterInfoAtIndex(size_t index) {
  initializeRegisterInfo();
  return index < 15 ? &register_info[index] : nullptr;
}
const RegisterSet *RegisterContextAVM::GetRegisterSet(size_t index) {
  initializeRegisterInfo();
  return index == 0 ? &register_set : nullptr;
}
bool RegisterContextAVM::ReadRegister(const RegisterInfo *info,
                                      RegisterValue &value) {
  try {
    uint32_t number = info->kinds[eRegisterKindLLDB];
    if (number >= 15)
      return false;
    auto &process = static_cast<ProcessAVM &>(*m_thread.GetProcess());
    avm_debug::Snapshot state = process.Snapshot();
    uint64_t raw = 0;
    if (number < 8)
      raw = state.registers[number];
    else if (number == 8)
      raw = state.sp;
    else if (number == 9)
      raw = state.pc;
    else if (number == 10)
      raw = state.cc;
    else {
      unsigned low = (number - 11) * 2;
      raw = state.registers[low] | (uint32_t(state.registers[low + 1]) << 16);
    }
    return value.SetUInt(raw, info->byte_size);
  } catch (const std::exception &) {
    return false;
  }
}

bool RegisterContextAVM::WriteRegister(const RegisterInfo *info,
                                       const RegisterValue &value) {
  try {
    auto &process = static_cast<ProcessAVM &>(*m_thread.GetProcess());
    process.WriteRegister(info->kinds[eRegisterKindLLDB], value.GetAsUInt64());
    return true;
  } catch (const std::exception &) {
    return false;
  }
}

bool ThreadAVM::CalculateStopInfo() {
  auto &process = static_cast<ProcessAVM &>(*GetProcess());
  avm_debug::Stop stopped = process.LastStop();
  StopInfoSP info;
  switch (stopped.reason) {
  case avm_debug::StopReason::Breakpoint: {
    BreakpointSiteSP site =
        process.GetBreakpointSiteList().FindByAddress(stopped.state.pc);
    if (site)
      info = StopInfo::CreateStopReasonWithBreakpointSiteID(*this, site->GetID());
    break;
  }
  case avm_debug::StopReason::Step:
    info = StopInfo::CreateStopReasonToTrace(*this);
    break;
  case avm_debug::StopReason::Watchpoint:
    if (stopped.access)
      info = StopInfo::CreateStopReasonWithWatchpointID(
          *this, stopped.access->id);
    break;
  case avm_debug::StopReason::Fault:
    info = StopInfo::CreateStopReasonWithException(*this, "AVM interpreter fault");
    break;
  case avm_debug::StopReason::DebugBreak:
    info = StopInfo::CreateStopReasonWithException(*this, "AVM SYS debug_break");
    break;
  case avm_debug::StopReason::Interrupt:
    info = StopInfo::CreateStopReasonWithInterrupt(*this, 2, "AVM interrupted");
    break;
  default:
    info = StopInfo::CreateStopReasonWithSignal(*this, 5, "AVM stopped");
    break;
  }
  if (!info)
    info = StopInfo::CreateStopReasonToTrace(*this);
  SetStopInfo(info);
  return true;
}

Status ProcessAVM::DoLaunch(Module *module, ProcessLaunchInfo &) {
  if (!module)
    return Status::FromErrorString("AVM launch requires an executable ELF");
  try {
    auto guard = LockEmulator();
    RemoveTemporaryImage();
    m_replay_final_cycle = 0;
    m_replay_paused = false;
    fs::path elf(module->GetFileSpec().GetPath());
    auto paths = avm_debug::runtime_paths("avm-lldb");
    m_image = avm_debug::temporary_image_path("avm-lldb");
    avm_debug::package_image(paths.image_tool, elf, m_image);
    avm_debug::Stop stopped = m_emulator.load(elf, m_image,
                                               paths.firmware, paths.boundary);
    m_elf = elf;
    m_profile.reset();
    m_replay_hash = avm_debug::hash_bytes("");
    if (!module->GetObjectFile()->SetLoadAddress(GetTarget(), 0, true))
      return Status::FromErrorString("cannot map AVM ELF sections into LLDB");
    {
      std::lock_guard<std::mutex> lock(m_stop_mutex);
      m_stop = stopped;
    }
    SetID(1);
    SetPrivateState(eStateStopped);
    return {};
  } catch (const std::exception &error) {
    return Status::FromErrorString(error.what());
  }
}

Status ProcessAVM::DoResume(RunDirection direction) {
  if (direction != RunDirection::eRunForward)
    return Status::FromErrorString("AVM reverse execution is unsupported");
  std::unique_lock<std::recursive_mutex> guard;
  try {
    guard = LockEmulator();
  } catch (const std::exception &error) {
    return Status::FromErrorString(error.what());
  }
  if (m_worker.joinable())
    m_worker.join();
  bool stepping = m_thread && m_thread->GetTemporaryResumeState() == eStateStepping;
  SetPrivateState(eStateRunning);
  m_worker = std::thread([this, stepping] {
    try {
      avm_debug::Stop stopped;
      {
        std::lock_guard<std::recursive_mutex> guard(m_emulator_mutex);
        stopped = stepping ? m_emulator.step()
                           : m_emulator.continue_execution();
      }
      {
        std::lock_guard<std::mutex> lock(m_stop_mutex);
        m_stop = stopped;
      }
      SetPrivateState(eStateStopped);
    } catch (...) {
      {
        std::lock_guard<std::mutex> lock(m_stop_mutex);
        m_stop.reason = avm_debug::StopReason::Fault;
      }
      SetPrivateState(eStateCrashed);
    }
  });
  return {};
}

size_t ProcessAVM::DoReadMemory(const ProcessAddress &process_addr, void *out,
                                size_t size,
                                Status &error) {
  addr_t address = process_addr.GetValue();
  try {
    auto guard = LockEmulator();
    bool data_space = address >= 0x01000000 && address < 0x01010000;
    bool typed_program_pointer =
        address >= 0x02000000 && address < 0x03000000;
    if (typed_program_pointer)
      address -= 0x02000000;
    if (data_space) {
      uint32_t raw = address - 0x01000000;
      if (raw >= 0xa00) {
        error = Status::FromErrorString("AVM data read is outside guest RAM");
        return 0;
      }
      size = std::min<size_t>(size, 0xa00 - raw);
    } else {
      if (address >= ProgramSize()) {
        error = Status::FromErrorString("AVM program read is outside FX image");
        return 0;
      }
      size = std::min<size_t>(size, ProgramSize() - address);
    }
    std::vector<uint8_t> bytes = data_space
        ? m_emulator.read_data(uint16_t(address), size)
        : m_emulator.read_program(uint32_t(address), size);
    std::memcpy(out, bytes.data(), bytes.size());
    return bytes.size();
  } catch (const std::exception &exception) {
    error = Status::FromErrorString(exception.what());
    return 0;
  }
}

size_t ProcessAVM::DoWriteMemory(addr_t address, const void *bytes,
                                 size_t size, Status &error) {
  try {
    auto guard = LockEmulator();
    if (address < 0x01000100 || address >= 0x01000a00) {
      error = Status::FromErrorString("AVM writes require mapped guest RAM");
      return 0;
    }
    size = std::min<size_t>(size, 0x01000a00 - address);
    auto *first = static_cast<const uint8_t *>(bytes);
    m_emulator.write_data(uint16_t(address),
                          std::vector<uint8_t>(first, first + size));
    return size;
  } catch (const std::exception &exception) {
    error = Status::FromErrorString(exception.what());
    return 0;
  }
}
} // namespace

LLDB_PLUGIN_DEFINE(ProcessAVM)
