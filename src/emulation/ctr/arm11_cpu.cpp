// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ctr/arm11_cpu.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <variant>

#include "dynarmic/interface/A32/a32.h"
#include "dynarmic/interface/A32/arch_version.h"
#include "dynarmic/interface/A32/config.h"
#include "dynarmic/interface/A32/coprocessor.h"
#include "dynarmic/interface/exclusive_monitor.h"
#include "dynarmic/interface/halt_reason.h"

namespace Emulation::Ctr {

namespace {

constexpr std::uint32_t Arm11Cpuid = 0x410F'B024u; // ARM11 MPCore r0p4
constexpr std::uint32_t CpsrUserMode = 0x0000'0010u;
constexpr std::uint32_t CpsrThumbBit = 0x0000'0020u;
constexpr std::uint32_t JitCodeCacheBytes = 16u * 1024u * 1024u;

std::uint64_t NoOpCoprocessorWrite(void*, std::uint32_t, std::uint32_t) {
    return 0u;
}

class Arm11Cp15 final : public Dynarmic::A32::Coprocessor {
public:
    std::uint32_t tpidruro = TlsAreaVAddr;
    std::uint32_t tpidrurw = 0u;
    std::uint32_t cpuid = Arm11Cpuid;
    std::uint32_t mpidr = 0u;

    std::optional<Callback> CompileInternalOperation(bool, unsigned, Dynarmic::A32::CoprocReg,
                                                     Dynarmic::A32::CoprocReg,
                                                     Dynarmic::A32::CoprocReg, unsigned) override {
        return std::nullopt;
    }

    CallbackOrAccessOneWord CompileSendOneWord(bool two, unsigned opc1,
                                               Dynarmic::A32::CoprocReg crn,
                                               Dynarmic::A32::CoprocReg crm,
                                               unsigned opc2) override {
        if (two || opc1 != 0u) {
            return std::monostate{};
        }

        if (crn == Dynarmic::A32::CoprocReg::C13 && crm == Dynarmic::A32::CoprocReg::C0 &&
            opc2 == 2u) {
            return &tpidrurw;
        }

        if (crn == Dynarmic::A32::CoprocReg::C7 &&
            (crm == Dynarmic::A32::CoprocReg::C5 || crm == Dynarmic::A32::CoprocReg::C10 ||
             crm == Dynarmic::A32::CoprocReg::C14)) {
            return Callback{&NoOpCoprocessorWrite, std::nullopt};
        }

        return std::monostate{};
    }

    CallbackOrAccessTwoWords CompileSendTwoWords(bool, unsigned,
                                                 Dynarmic::A32::CoprocReg) override {
        return std::monostate{};
    }

    CallbackOrAccessOneWord CompileGetOneWord(bool two, unsigned opc1,
                                              Dynarmic::A32::CoprocReg crn,
                                              Dynarmic::A32::CoprocReg crm,
                                              unsigned opc2) override {
        if (two || opc1 != 0u) {
            return std::monostate{};
        }

        if (crn == Dynarmic::A32::CoprocReg::C0 && crm == Dynarmic::A32::CoprocReg::C0) {
            if (opc2 == 0u) {
                return &cpuid;
            }
            if (opc2 == 5u) {
                return &mpidr;
            }
        }

        if (crn == Dynarmic::A32::CoprocReg::C13 && crm == Dynarmic::A32::CoprocReg::C0) {
            if (opc2 == 2u) {
                return &tpidrurw;
            }
            if (opc2 == 3u) {
                return &tpidruro;
            }
        }

        return std::monostate{};
    }

    CallbackOrAccessTwoWords CompileGetTwoWords(bool, unsigned, Dynarmic::A32::CoprocReg) override {
        return std::monostate{};
    }

    std::optional<Callback> CompileLoadWords(bool, bool, Dynarmic::A32::CoprocReg,
                                             std::optional<std::uint8_t>) override {
        return std::nullopt;
    }

    std::optional<Callback> CompileStoreWords(bool, bool, Dynarmic::A32::CoprocReg,
                                              std::optional<std::uint8_t>) override {
        return std::nullopt;
    }
};

class Arm11Callbacks final : public Dynarmic::A32::UserCallbacks {
public:
    MemorySystem* memory = nullptr;
    KernelSystem* kernel = nullptr;
    CoreTiming* timing = nullptr;
    Dynarmic::A32::Jit* jit = nullptr;
    Dynarmic::ExclusiveMonitor* exclusive_monitor = nullptr;
    Arm11Cp15* cp15 = nullptr;
    ExecutionError* error = nullptr;
    std::uint64_t ticks_remaining = 0u;
    bool faulted = false;

    void RecordMemoryFault(const MemoryError& mem_err, std::uint32_t fault_pc) {
        if (!faulted) {
            faulted = true;
            if (error != nullptr) {
                const bool is_nx = mem_err.access == AccessKind::Fetch &&
                                   mem_err.kind == MemoryErrorKind::PermissionDenied;
                *error = ExecutionError{
                    .kind = is_nx ? ExecutionErrorKind::NoExecuteFault
                                  : ExecutionErrorKind::MemoryFault,
                    .pc = fault_pc,
                    .info = mem_err.address,
                    .memory = mem_err,
                };
            }
        }
        if (jit != nullptr) {
            jit->HaltExecution(Dynarmic::HaltReason::MemoryAbort);
        }
    }

    void RecordExceptionFault(ExecutionErrorKind kind, std::uint32_t fault_pc,
                              std::uint32_t info_word) {
        if (!faulted) {
            faulted = true;
            if (error != nullptr) {
                *error = ExecutionError{
                    .kind = kind,
                    .pc = fault_pc,
                    .info = info_word,
                    .memory = MemoryError{},
                };
            }
        }
        if (jit != nullptr) {
            jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
        }
    }

    std::optional<std::uint32_t> MemoryReadCode(Dynarmic::A32::VAddr vaddr) override {
        return memory->ReadCode(vaddr, nullptr);
    }

    std::uint64_t MemoryRead(Dynarmic::A32::VAddr vaddr, std::size_t size) override {
        MemoryError mem_err{};
        switch (size) {
        case 1u:
            if (const auto val = memory->Read8(vaddr, &mem_err); val.has_value()) {
                return *val;
            }
            break;
        case 2u:
            if (const auto val = memory->Read16(vaddr, &mem_err); val.has_value()) {
                return *val;
            }
            break;
        case 4u:
            if (const auto val = memory->Read32(vaddr, &mem_err); val.has_value()) {
                return *val;
            }
            break;
        case 8u:
            if (const auto val = memory->Read64(vaddr, &mem_err); val.has_value()) {
                return *val;
            }
            break;
        default:
            mem_err = MemoryError{
                .kind = MemoryErrorKind::Misaligned,
                .access = AccessKind::Read,
                .address = vaddr,
                .size = static_cast<std::uint32_t>(size),
            };
            break;
        }

        RecordMemoryFault(mem_err, jit != nullptr ? jit->Regs()[15] : 0u);
        return 0u;
    }

    void MemoryWrite(Dynarmic::A32::VAddr vaddr, std::uint64_t value, std::size_t size) override {
        MemoryError mem_err{};
        bool ok = false;
        switch (size) {
        case 1u:
            ok = memory->Write8(vaddr, static_cast<std::uint8_t>(value), &mem_err);
            break;
        case 2u:
            ok = memory->Write16(vaddr, static_cast<std::uint16_t>(value), &mem_err);
            break;
        case 4u:
            ok = memory->Write32(vaddr, static_cast<std::uint32_t>(value), &mem_err);
            break;
        case 8u:
            ok = memory->Write64(vaddr, value, &mem_err);
            break;
        default:
            mem_err = MemoryError{
                .kind = MemoryErrorKind::Misaligned,
                .access = AccessKind::Write,
                .address = vaddr,
                .size = static_cast<std::uint32_t>(size),
            };
            ok = false;
            break;
        }

        if (!ok) {
            RecordMemoryFault(mem_err, jit != nullptr ? jit->Regs()[15] : 0u);
        }
    }

    template <typename T, typename ReadFn, typename WriteFn>
    bool WriteExclusive(Dynarmic::A32::VAddr vaddr, T value, T expected, ReadFn read_fn,
                        WriteFn write_fn) {
        // Dynarmic invokes this inside ExclusiveMonitor::DoExclusiveOperation while holding its
        // spinlock, so compare against current memory and commit directly.
        MemoryError mem_err{};
        const auto current = (memory->*read_fn)(vaddr, &mem_err);
        if (!current.has_value()) {
            RecordMemoryFault(mem_err, jit != nullptr ? jit->Regs()[15] : 0u);
            return false;
        }
        if (*current != expected) {
            return false;
        }
        if (!(memory->*write_fn)(vaddr, value, &mem_err)) {
            RecordMemoryFault(mem_err, jit != nullptr ? jit->Regs()[15] : 0u);
            return false;
        }
        return true;
    }

    bool MemoryWriteExclusive8(Dynarmic::A32::VAddr vaddr, std::uint8_t value,
                               std::uint8_t expected) override {
        return WriteExclusive(vaddr, value, expected, &MemorySystem::Read8,
                              &MemorySystem::Write8);
    }

    bool MemoryWriteExclusive16(Dynarmic::A32::VAddr vaddr, std::uint16_t value,
                                std::uint16_t expected) override {
        return WriteExclusive(vaddr, value, expected, &MemorySystem::Read16,
                              &MemorySystem::Write16);
    }

    bool MemoryWriteExclusive32(Dynarmic::A32::VAddr vaddr, std::uint32_t value,
                                std::uint32_t expected) override {
        return WriteExclusive(vaddr, value, expected, &MemorySystem::Read32,
                              &MemorySystem::Write32);
    }

    bool MemoryWriteExclusive64(Dynarmic::A32::VAddr vaddr, std::uint64_t value,
                                std::uint64_t expected) override {
        return WriteExclusive(vaddr, value, expected, &MemorySystem::Read64,
                              &MemorySystem::Write64);
    }

    void CallSVC(std::uint32_t swi) override {
        SvcCpuContext ctx{jit->Regs(), cp15->tpidruro};
        kernel->HandleSvc(swi, ctx, *memory, *timing);
        if (kernel->HasProcessExited() || kernel->HasGuestBreak()) {
            jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
        }
    }

    void ExceptionRaised(Dynarmic::A32::VAddr pc, Dynarmic::A32::Exception exception) override {
        const bool is_thumb = jit != nullptr && (jit->Cpsr() & CpsrThumbBit) != 0u;
        const std::uint32_t aligned_pc = is_thumb ? (pc & ~3u) : pc;

        switch (exception) {
        case Dynarmic::A32::Exception::SendEvent:
        case Dynarmic::A32::Exception::SendEventLocal:
        case Dynarmic::A32::Exception::WaitForInterrupt:
        case Dynarmic::A32::Exception::WaitForEvent:
        case Dynarmic::A32::Exception::Yield:
        case Dynarmic::A32::Exception::PreloadData:
        case Dynarmic::A32::Exception::PreloadDataWithIntentToWrite:
        case Dynarmic::A32::Exception::PreloadInstruction:
            return;

        case Dynarmic::A32::Exception::NoExecuteFault: {
            MemoryError mem_err{};
            if (memory->ReadCode(aligned_pc, &mem_err).has_value() && is_thumb) {
                static_cast<void>(memory->ReadCode(aligned_pc + 4u, &mem_err));
            }
            if (mem_err.Ok()) {
                mem_err = MemoryError{
                    .kind = MemoryErrorKind::PermissionDenied,
                    .access = AccessKind::Fetch,
                    .address = pc,
                    .size = is_thumb ? 2u : 4u,
                };
            }
            RecordMemoryFault(mem_err, pc);
            return;
        }

        case Dynarmic::A32::Exception::UndefinedInstruction:
        case Dynarmic::A32::Exception::UnpredictableInstruction:
        case Dynarmic::A32::Exception::DecodeError:
        case Dynarmic::A32::Exception::Breakpoint: {
            const ExecutionErrorKind kind =
                (exception == Dynarmic::A32::Exception::UndefinedInstruction)
                    ? ExecutionErrorKind::UndefinedInstruction
                : (exception == Dynarmic::A32::Exception::UnpredictableInstruction)
                    ? ExecutionErrorKind::UnpredictableInstruction
                : (exception == Dynarmic::A32::Exception::DecodeError)
                    ? ExecutionErrorKind::DecodeError
                    : ExecutionErrorKind::Breakpoint;
            const std::uint32_t instr = memory->ReadCode(aligned_pc, nullptr).value_or(0u);
            RecordExceptionFault(kind, pc, instr);
            return;
        }
        }
    }

    void AddTicks(std::uint64_t ticks) override {
        ticks_remaining = (ticks >= ticks_remaining) ? 0u : (ticks_remaining - ticks);
        timing->AddTicks(ticks);
    }

    std::uint64_t GetTicksRemaining() override {
        return ticks_remaining;
    }
};

} // namespace

struct Arm11Cpu::Impl {
    MemorySystem& memory;
    KernelSystem& kernel;
    CoreTiming& timing;
    Dynarmic::ExclusiveMonitor monitor;
    std::shared_ptr<Arm11Cp15> cp15;
    Arm11Callbacks callbacks;
    std::unique_ptr<Dynarmic::A32::Jit> jit;

    Impl(MemorySystem& mem, KernelSystem& kern, CoreTiming& time)
        : memory(mem)
        , kernel(kern)
        , timing(time)
        , monitor(1u)
        , cp15(std::make_shared<Arm11Cp15>())
        , callbacks()
        , jit() {
        callbacks.memory = &memory;
        callbacks.kernel = &kernel;
        callbacks.timing = &timing;
        callbacks.exclusive_monitor = &monitor;
        callbacks.cp15 = cp15.get();

        Dynarmic::A32::UserConfig conf{};
        conf.callbacks = &callbacks;
        conf.global_monitor = &monitor;
        conf.coprocessors[15] = cp15;
        conf.arch_version = Dynarmic::A32::ArchVersion::v6K;
        conf.code_cache_size = JitCodeCacheBytes;
        conf.check_halt_on_memory_access = true;
        conf.always_little_endian = true;
        conf.enable_cycle_counting = true;
        conf.define_unpredictable_behaviour = true;

        jit = std::make_unique<Dynarmic::A32::Jit>(conf);
        callbacks.jit = jit.get();
    }
};

Arm11Cpu::Arm11Cpu(MemorySystem& memory, KernelSystem& kernel, CoreTiming& timing)
    : impl_(std::make_unique<Impl>(memory, kernel, timing)) {}

Arm11Cpu::~Arm11Cpu() = default;

void Arm11Cpu::Reset(std::uint32_t entry_pc, std::uint32_t sp, std::uint32_t tls_vaddr) {
    impl_->jit->Reset();
    impl_->jit->ClearExclusiveState();
    impl_->monitor.Clear();

    impl_->jit->Regs().fill(0u);
    impl_->jit->ExtRegs().fill(0u);

    const bool is_thumb = (entry_pc & 1u) != 0u;
    impl_->jit->Regs()[13] = sp;
    impl_->jit->Regs()[15] = is_thumb ? (entry_pc & ~1u) : (entry_pc & ~3u);
    impl_->jit->SetCpsr(CpsrUserMode | (is_thumb ? CpsrThumbBit : 0u));
    impl_->jit->SetFpscr(0u);

    impl_->cp15->tpidruro = tls_vaddr;
    impl_->cp15->tpidrurw = 0u;

    impl_->callbacks.faulted = false;
    impl_->callbacks.error = nullptr;
    impl_->callbacks.ticks_remaining = 0u;

    impl_->jit->ClearCache();
}

bool Arm11Cpu::Step(ExecutionError& error) {
    error = ExecutionError{};
    impl_->callbacks.faulted = false;
    impl_->callbacks.error = &error;
    impl_->callbacks.ticks_remaining = 1u;

    impl_->jit->ClearHalt(Dynarmic::HaltReason::MemoryAbort | Dynarmic::HaltReason::UserDefined1 |
                          Dynarmic::HaltReason::Step);
    static_cast<void>(impl_->jit->Step());
    impl_->timing.Advance();

    impl_->callbacks.error = nullptr;
    return !impl_->callbacks.faulted;
}

bool Arm11Cpu::Run(std::uint64_t cycles, ExecutionError& error) {
    error = ExecutionError{};
    impl_->callbacks.faulted = false;
    impl_->callbacks.error = &error;
    impl_->callbacks.ticks_remaining = cycles;

    impl_->jit->ClearHalt(Dynarmic::HaltReason::MemoryAbort | Dynarmic::HaltReason::UserDefined1 |
                          Dynarmic::HaltReason::Step);

    while (impl_->callbacks.ticks_remaining > 0u && !impl_->callbacks.faulted &&
           !impl_->kernel.HasProcessExited() && !impl_->kernel.HasGuestBreak()) {
        const std::uint64_t ticks_before = impl_->callbacks.ticks_remaining;
        const Dynarmic::HaltReason halt_reason = impl_->jit->Run();
        impl_->timing.Advance();

        if (Dynarmic::Has(halt_reason, Dynarmic::HaltReason::MemoryAbort) ||
            Dynarmic::Has(halt_reason, Dynarmic::HaltReason::UserDefined1)) {
            break;
        }
        if (!Dynarmic::Has(halt_reason, Dynarmic::HaltReason::CacheInvalidation) &&
            impl_->callbacks.ticks_remaining == ticks_before) {
            break;
        }
    }

    impl_->callbacks.error = nullptr;
    return !impl_->callbacks.faulted;
}

void Arm11Cpu::ClearCache() {
    impl_->jit->ClearCache();
}

void Arm11Cpu::InvalidateCacheRange(std::uint32_t addr, std::size_t length) {
    impl_->jit->InvalidateCacheRange(addr, length);
}

std::uint32_t Arm11Cpu::Pc() const {
    return impl_->jit->Regs()[15];
}

std::uint32_t Arm11Cpu::Register(std::uint8_t index) const {
    return index < 16u ? impl_->jit->Regs()[index] : 0u;
}

void Arm11Cpu::SetRegister(std::uint8_t index, std::uint32_t value) {
    if (index < 16u) {
        impl_->jit->Regs()[index] = value;
    }
}

std::uint32_t Arm11Cpu::Cpsr() const {
    return impl_->jit->Cpsr();
}

void Arm11Cpu::SetCpsr(std::uint32_t value) {
    impl_->jit->SetCpsr(value);
}

std::uint32_t Arm11Cpu::TlsVAddr() const {
    return impl_->cp15->tpidruro;
}

} // namespace Emulation::Ctr
