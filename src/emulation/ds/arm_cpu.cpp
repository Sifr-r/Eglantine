// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "emulation/ds/arm_cpu.h"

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
#include "dynarmic/interface/halt_reason.h"

namespace Emulation::Ds {
namespace {

constexpr std::uint32_t Cp15DefaultCpuId = 0x41059461u;
constexpr std::uint32_t Cp15DefaultCacheType = 0x0F0D2112u;
constexpr std::uint32_t Cp15DefaultTcmSize = 0x00140180u;
constexpr std::uint32_t Cp15DefaultControl = 0x00052078u;
constexpr std::uint32_t Cp15DefaultDtcmReg = 0x0B00000Au;
constexpr std::uint32_t Cp15DefaultItcmReg = 0x00000020u;

constexpr std::uint32_t Cp15ControlDtcmEnableBit = 1u << 16;
constexpr std::uint32_t Cp15ControlItcmEnableBit = 1u << 18;

constexpr std::uint32_t CpsrSystemMode = 0x0000'001Fu;
constexpr std::uint32_t CpsrThumbBit = 0x0000'0020u;

constexpr std::uint32_t CodeCacheSizeBytes = 16u * 1024u * 1024u;

constexpr std::uint32_t DecodeTcmSize(std::uint32_t reg) {
    const std::uint32_t shift = (reg >> 1) & 0x1Fu;
    if (shift >= 23u) {
        return 0x8000'0000u;
    }
    return 512u << shift;
}

class Arm9Cp15 final : public Dynarmic::A32::Coprocessor {
public:
    explicit Arm9Cp15(MemoryBus* bus) : bus_(bus) {}

    void SetJit(Dynarmic::A32::Jit* jit) {
        jit_ = jit;
    }

    void Reset() {
        cpuid_ = Cp15DefaultCpuId;
        cache_type_ = Cp15DefaultCacheType;
        tcm_size_ = Cp15DefaultTcmSize;
        control_ = Cp15DefaultControl;
        dtcm_reg_ = Cp15DefaultDtcmReg;
        itcm_reg_ = Cp15DefaultItcmReg;
        mpu_dcache_ = 0;
        mpu_icache_ = 0;
        mpu_wbuf_ = 0;
        mpu_dperm_ = 0;
        mpu_iperm_ = 0;
        mpu_regions_.fill(0);
        trace_proc_id_ = 0;
        ApplyTcmConfig();
    }

    void ApplyTcmConfig() const {
        if (bus_ == nullptr) {
            return;
        }
        const bool itcm_enabled = (control_ & Cp15ControlItcmEnableBit) != 0u;
        const bool dtcm_enabled = (control_ & Cp15ControlDtcmEnableBit) != 0u;
        const std::uint32_t itcm_size = DecodeTcmSize(itcm_reg_);
        const std::uint32_t dtcm_base = dtcm_reg_ & 0xFFFF'F000u;
        const std::uint32_t dtcm_size = DecodeTcmSize(dtcm_reg_);
        bus_->SetItcmConfig(itcm_enabled, itcm_size);
        bus_->SetDtcmConfig(dtcm_enabled, dtcm_base, dtcm_size);
    }

    std::optional<Callback> CompileInternalOperation(bool /*two*/, unsigned /*opc1*/,
                                                     Dynarmic::A32::CoprocReg /*CRd*/,
                                                     Dynarmic::A32::CoprocReg /*CRn*/,
                                                     Dynarmic::A32::CoprocReg /*CRm*/,
                                                     unsigned /*opc2*/) override {
        return std::nullopt;
    }

    CallbackOrAccessOneWord CompileSendOneWord(bool two, unsigned opc1,
                                               Dynarmic::A32::CoprocReg CRn,
                                               Dynarmic::A32::CoprocReg CRm,
                                               unsigned opc2) override {
        if (two || opc1 != 0u) {
            return std::monostate{};
        }

        using Dynarmic::A32::CoprocReg;

        if (CRn == CoprocReg::C1 && CRm == CoprocReg::C0 && opc2 == 0u) {
            return Callback{&WriteControlCallback, this};
        }

        if (CRn == CoprocReg::C2 && CRm == CoprocReg::C0) {
            if (opc2 == 0u) {
                return &mpu_dcache_;
            }
            if (opc2 == 1u) {
                return &mpu_icache_;
            }
        }

        if (CRn == CoprocReg::C3 && CRm == CoprocReg::C0 && opc2 == 0u) {
            return &mpu_wbuf_;
        }

        if (CRn == CoprocReg::C5 && CRm == CoprocReg::C0) {
            if (opc2 == 0u || opc2 == 2u) {
                return &mpu_dperm_;
            }
            if (opc2 == 1u || opc2 == 3u) {
                return &mpu_iperm_;
            }
        }

        if (CRn == CoprocReg::C6 && opc2 == 0u) {
            const auto region = static_cast<std::size_t>(CRm);
            if (region < mpu_regions_.size()) {
                return &mpu_regions_[region];
            }
        }

        if (CRn == CoprocReg::C7) {
            if (CRm == CoprocReg::C0 && opc2 == 4u) {
                return Callback{&WaitForInterruptCallback, this};
            }
            if (CRm == CoprocReg::C5 || CRm == CoprocReg::C6 || CRm == CoprocReg::C10 ||
                CRm == CoprocReg::C14) {
                return Callback{&NoOpCallback, this};
            }
        }

        if (CRn == CoprocReg::C9 && CRm == CoprocReg::C1) {
            if (opc2 == 0u) {
                return Callback{&WriteDtcmRegCallback, this};
            }
            if (opc2 == 1u) {
                return Callback{&WriteItcmRegCallback, this};
            }
        }

        if (CRn == CoprocReg::C13 && CRm == CoprocReg::C0 && (opc2 == 0u || opc2 == 1u)) {
            return &trace_proc_id_;
        }

        return std::monostate{};
    }

    CallbackOrAccessTwoWords CompileSendTwoWords(bool /*two*/, unsigned /*opc*/,
                                                 Dynarmic::A32::CoprocReg /*CRm*/) override {
        return std::monostate{};
    }

    CallbackOrAccessOneWord CompileGetOneWord(bool two, unsigned opc1,
                                              Dynarmic::A32::CoprocReg CRn,
                                              Dynarmic::A32::CoprocReg CRm,
                                              unsigned opc2) override {
        if (two || opc1 != 0u) {
            return std::monostate{};
        }

        using Dynarmic::A32::CoprocReg;

        if (CRn == CoprocReg::C0 && CRm == CoprocReg::C0) {
            if (opc2 == 0u) {
                return &cpuid_;
            }
            if (opc2 == 1u) {
                return &cache_type_;
            }
            if (opc2 == 2u) {
                return &tcm_size_;
            }
        }

        if (CRn == CoprocReg::C1 && CRm == CoprocReg::C0 && opc2 == 0u) {
            return &control_;
        }

        if (CRn == CoprocReg::C2 && CRm == CoprocReg::C0) {
            if (opc2 == 0u) {
                return &mpu_dcache_;
            }
            if (opc2 == 1u) {
                return &mpu_icache_;
            }
        }

        if (CRn == CoprocReg::C3 && CRm == CoprocReg::C0 && opc2 == 0u) {
            return &mpu_wbuf_;
        }

        if (CRn == CoprocReg::C5 && CRm == CoprocReg::C0) {
            if (opc2 == 0u || opc2 == 2u) {
                return &mpu_dperm_;
            }
            if (opc2 == 1u || opc2 == 3u) {
                return &mpu_iperm_;
            }
        }

        if (CRn == CoprocReg::C6 && opc2 == 0u) {
            const auto region = static_cast<std::size_t>(CRm);
            if (region < mpu_regions_.size()) {
                return &mpu_regions_[region];
            }
        }

        if (CRn == CoprocReg::C9 && CRm == CoprocReg::C1) {
            if (opc2 == 0u) {
                return &dtcm_reg_;
            }
            if (opc2 == 1u) {
                return &itcm_reg_;
            }
        }

        if (CRn == CoprocReg::C13 && CRm == CoprocReg::C0 && (opc2 == 0u || opc2 == 1u)) {
            return &trace_proc_id_;
        }

        return std::monostate{};
    }

    CallbackOrAccessTwoWords CompileGetTwoWords(bool /*two*/, unsigned /*opc*/,
                                                Dynarmic::A32::CoprocReg /*CRm*/) override {
        return std::monostate{};
    }

    std::optional<Callback> CompileLoadWords(bool /*two*/, bool /*long_transfer*/,
                                             Dynarmic::A32::CoprocReg /*CRd*/,
                                             std::optional<std::uint8_t> /*option*/) override {
        return std::nullopt;
    }

    std::optional<Callback> CompileStoreWords(bool /*two*/, bool /*long_transfer*/,
                                              Dynarmic::A32::CoprocReg /*CRd*/,
                                              std::optional<std::uint8_t> /*option*/) override {
        return std::nullopt;
    }

private:
    static std::uint64_t NoOpCallback(void* /*user_arg*/, std::uint32_t /*arg0*/,
                                      std::uint32_t /*arg1*/) {
        return 0;
    }

    static std::uint64_t WriteControlCallback(void* user_arg, std::uint32_t arg0,
                                              std::uint32_t /*arg1*/) {
        auto* self = static_cast<Arm9Cp15*>(user_arg);
        const bool prev_itcm = (self->control_ & Cp15ControlItcmEnableBit) != 0u;
        self->control_ = arg0;
        self->ApplyTcmConfig();
        const bool next_itcm = (self->control_ & Cp15ControlItcmEnableBit) != 0u;
        if (prev_itcm != next_itcm && self->jit_ != nullptr) {
            self->jit_->ClearCache();
        }
        return 0;
    }

    static std::uint64_t WriteDtcmRegCallback(void* user_arg, std::uint32_t arg0,
                                              std::uint32_t /*arg1*/) {
        auto* self = static_cast<Arm9Cp15*>(user_arg);
        self->dtcm_reg_ = arg0;
        self->ApplyTcmConfig();
        return 0;
    }

    static std::uint64_t WriteItcmRegCallback(void* user_arg, std::uint32_t arg0,
                                              std::uint32_t /*arg1*/) {
        auto* self = static_cast<Arm9Cp15*>(user_arg);
        const std::uint32_t prev_itcm_reg = self->itcm_reg_;
        self->itcm_reg_ = arg0;
        self->ApplyTcmConfig();
        if (prev_itcm_reg != arg0 && self->jit_ != nullptr) {
            self->jit_->ClearCache();
        }
        return 0;
    }

    static std::uint64_t WaitForInterruptCallback(void* user_arg, std::uint32_t /*arg0*/,
                                                  std::uint32_t /*arg1*/) {
        auto* self = static_cast<Arm9Cp15*>(user_arg);
        if (self->bus_ != nullptr) {
            self->bus_->SetHalted(CpuId::Arm9, true);
        }
        if (self->jit_ != nullptr) {
            self->jit_->HaltExecution(Dynarmic::HaltReason::UserDefined1);
        }
        return 0;
    }

    MemoryBus* bus_ = nullptr;
    Dynarmic::A32::Jit* jit_ = nullptr;

    std::uint32_t cpuid_ = Cp15DefaultCpuId;
    std::uint32_t cache_type_ = Cp15DefaultCacheType;
    std::uint32_t tcm_size_ = Cp15DefaultTcmSize;
    std::uint32_t control_ = Cp15DefaultControl;
    std::uint32_t dtcm_reg_ = Cp15DefaultDtcmReg;
    std::uint32_t itcm_reg_ = Cp15DefaultItcmReg;

    std::uint32_t mpu_dcache_ = 0;
    std::uint32_t mpu_icache_ = 0;
    std::uint32_t mpu_wbuf_ = 0;
    std::uint32_t mpu_dperm_ = 0;
    std::uint32_t mpu_iperm_ = 0;
    std::array<std::uint32_t, 8> mpu_regions_{};
    std::uint32_t trace_proc_id_ = 0;
};

struct DsCallbacks final : public Dynarmic::A32::UserCallbacks {
    DsCallbacks(CpuId cpu_id, MemoryBus* memory_bus) : id(cpu_id), bus(memory_bus) {}

    void RecordMemoryFault(const MemoryError& mem_err, std::uint32_t fault_pc) {
        if (!faulted) {
            faulted = true;
            if (error != nullptr) {
                *error = ExecutionError{
                    .kind = ExecutionErrorKind::MemoryFault,
                    .cpu = id,
                    .pc = fault_pc,
                    .info = 0,
                    .memory = mem_err,
                };
            }
        }
        if (jit != nullptr) {
            jit->HaltExecution(Dynarmic::HaltReason::MemoryAbort);
        }
    }

    std::optional<std::uint32_t> MemoryReadCode(Dynarmic::A32::VAddr vaddr) override {
        MemoryError mem_err{};
        const std::optional<std::uint32_t> result = bus->ReadCode(id, vaddr, &mem_err);
        if (!result.has_value()) {
            if (mem_err.Ok()) {
                mem_err = MemoryError{
                    .kind = MemoryErrorKind::Unmapped,
                    .cpu = id,
                    .access = AccessKind::Fetch,
                    .address = vaddr,
                    .size = 4,
                };
            }
            RecordMemoryFault(mem_err, vaddr);
            return std::nullopt;
        }
        return result;
    }

    std::uint64_t MemoryRead(Dynarmic::A32::VAddr vaddr, std::size_t size) override {
        MemoryError mem_err{};
        std::uint64_t value = 0;

        switch (size) {
        case 1:
            value = bus->Read8(id, vaddr, &mem_err);
            break;
        case 2:
            value = bus->Read16(id, vaddr, &mem_err);
            break;
        case 4:
            value = bus->Read32(id, vaddr, &mem_err);
            break;
        case 8: {
            const std::uint32_t lo = bus->Read32(id, vaddr, &mem_err);
            if (mem_err.Ok()) {
                if (vaddr > 0xFFFF'FFFCu) {
                    mem_err = MemoryError{
                        .kind = MemoryErrorKind::AddressOverflow,
                        .cpu = id,
                        .access = AccessKind::Read,
                        .address = vaddr,
                        .size = 8,
                    };
                } else {
                    const std::uint32_t hi = bus->Read32(id, vaddr + 4u, &mem_err);
                    value = static_cast<std::uint64_t>(lo) | (static_cast<std::uint64_t>(hi) << 32);
                }
            }
            break;
        }
        default:
            mem_err = MemoryError{
                .kind = MemoryErrorKind::Misaligned,
                .cpu = id,
                .access = AccessKind::Read,
                .address = vaddr,
                .size = static_cast<std::uint32_t>(size),
            };
            break;
        }

        if (!mem_err.Ok()) {
            const std::uint32_t fault_pc = (jit != nullptr) ? jit->Regs()[15] : vaddr;
            RecordMemoryFault(mem_err, fault_pc);
            return 0;
        }
        return value;
    }

    void MemoryWrite(Dynarmic::A32::VAddr vaddr, std::uint64_t value, std::size_t size) override {
        MemoryError mem_err{};

        switch (size) {
        case 1:
            bus->Write8(id, vaddr, static_cast<std::uint8_t>(value), &mem_err);
            break;
        case 2:
            bus->Write16(id, vaddr, static_cast<std::uint16_t>(value), &mem_err);
            break;
        case 4:
            bus->Write32(id, vaddr, static_cast<std::uint32_t>(value), &mem_err);
            break;
        case 8:
            bus->Write32(id, vaddr, static_cast<std::uint32_t>(value & 0xFFFF'FFFFu), &mem_err);
            if (mem_err.Ok()) {
                if (vaddr > 0xFFFF'FFFCu) {
                    mem_err = MemoryError{
                        .kind = MemoryErrorKind::AddressOverflow,
                        .cpu = id,
                        .access = AccessKind::Write,
                        .address = vaddr,
                        .size = 8,
                    };
                } else {
                    bus->Write32(id, vaddr + 4u, static_cast<std::uint32_t>(value >> 32), &mem_err);
                }
            }
            break;
        default:
            mem_err = MemoryError{
                .kind = MemoryErrorKind::Misaligned,
                .cpu = id,
                .access = AccessKind::Write,
                .address = vaddr,
                .size = static_cast<std::uint32_t>(size),
            };
            break;
        }

        if (!mem_err.Ok()) {
            const std::uint32_t fault_pc = (jit != nullptr) ? jit->Regs()[15] : vaddr;
            RecordMemoryFault(mem_err, fault_pc);
        }
    }

    void CallSVC(std::uint32_t swi) override {
        if (jit == nullptr) {
            return;
        }
        const bool is_thumb = (jit->Cpsr() & CpsrThumbBit) != 0u;
        std::uint8_t num = is_thumb ? static_cast<std::uint8_t>(swi & 0xFFu)
                                    : static_cast<std::uint8_t>((swi >> 16) & 0xFFu);
        if (!is_thumb && num == 0u && (swi & 0xFFu) != 0u) {
            num = static_cast<std::uint8_t>(swi & 0xFFu);
        }
        bus->HandleSwi(id, num, jit->Regs());
        if (bus->IsHalted(id)) {
            jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
        }
    }

    void ExceptionRaised(Dynarmic::A32::VAddr pc, Dynarmic::A32::Exception exception) override {
        using Dynarmic::A32::Exception;

        ExecutionErrorKind fault_kind = ExecutionErrorKind::None;
        switch (exception) {
        case Exception::WaitForInterrupt:
            bus->SetHalted(id, true);
            if (jit != nullptr) {
                jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
            }
            return;
        case Exception::SendEvent:
        case Exception::SendEventLocal:
        case Exception::WaitForEvent:
        case Exception::Yield:
        case Exception::PreloadData:
        case Exception::PreloadDataWithIntentToWrite:
        case Exception::PreloadInstruction:
            return;
        case Exception::UndefinedInstruction:
            fault_kind = ExecutionErrorKind::UndefinedInstruction;
            break;
        case Exception::UnpredictableInstruction:
            fault_kind = ExecutionErrorKind::UnpredictableInstruction;
            break;
        case Exception::DecodeError:
            fault_kind = ExecutionErrorKind::DecodeError;
            break;
        case Exception::NoExecuteFault:
            fault_kind = ExecutionErrorKind::NoExecuteFault;
            break;
        case Exception::Breakpoint:
            fault_kind = ExecutionErrorKind::Breakpoint;
            break;
        }

        if (!faulted) {
            faulted = true;
            if (error != nullptr) {
                *error = ExecutionError{
                    .kind = fault_kind,
                    .cpu = id,
                    .pc = pc,
                    .info = static_cast<std::uint32_t>(exception),
                    .memory = {},
                };
            }
        }
        if (jit != nullptr) {
            jit->HaltExecution(Dynarmic::HaltReason::UserDefined1);
        }
    }

    void AddTicks(std::uint64_t ticks) override {
        if (ticks >= ticks_remaining) {
            ticks_remaining = 0;
        } else {
            ticks_remaining -= ticks;
        }
    }

    std::uint64_t GetTicksRemaining() override {
        return ticks_remaining;
    }

    CpuId id;
    MemoryBus* bus = nullptr;
    Dynarmic::A32::Jit* jit = nullptr;
    ExecutionError* error = nullptr;
    std::uint64_t ticks_remaining = 0;
    bool faulted = false;
};

} // namespace

struct ArmCpu::Impl {
    Impl(CpuId cpu_id, MemoryBus& memory_bus)
        : id(cpu_id),
          bus(memory_bus),
          cp15(cpu_id == CpuId::Arm9 ? std::make_shared<Arm9Cp15>(&memory_bus) : nullptr),
          callbacks(cpu_id, &memory_bus),
          jit(nullptr) {
        Dynarmic::A32::UserConfig config{};
        config.callbacks = &callbacks;
        config.arch_version = (cpu_id == CpuId::Arm9) ? Dynarmic::A32::ArchVersion::v5TE
                                                      : Dynarmic::A32::ArchVersion::v4T;
        if (cp15) {
            config.coprocessors[15] = cp15;
        }
        config.code_cache_size = CodeCacheSizeBytes;
        config.processor_id = static_cast<std::uint8_t>(cpu_id);
        config.check_halt_on_memory_access = true;
        config.always_little_endian = true;
        config.enable_cycle_counting = true;
        config.define_unpredictable_behaviour = true;

        jit = std::make_unique<Dynarmic::A32::Jit>(config);
        callbacks.jit = jit.get();
        if (cp15) {
            cp15->SetJit(jit.get());
            cp15->ApplyTcmConfig();
        }
    }

    CpuId id;
    MemoryBus& bus;
    std::shared_ptr<Arm9Cp15> cp15;
    DsCallbacks callbacks;
    std::unique_ptr<Dynarmic::A32::Jit> jit;
};

ArmCpu::ArmCpu(CpuId id, MemoryBus& bus) : impl_(std::make_unique<Impl>(id, bus)) {}

ArmCpu::~ArmCpu() = default;

void ArmCpu::Reset(std::uint32_t entry_pc, std::uint32_t sp) {
    impl_->jit->Reset();
    impl_->jit->ClearCache();
    if (impl_->cp15) {
        impl_->cp15->Reset();
    }

    impl_->callbacks.faulted = false;
    impl_->callbacks.error = nullptr;
    impl_->callbacks.ticks_remaining = 0;

    auto& regs = impl_->jit->Regs();
    regs.fill(0);
    regs[13] = sp;
    regs[14] = entry_pc;
    regs[15] = entry_pc & ~1u;

    const std::uint32_t cpsr = CpsrSystemMode | (((entry_pc & 1u) != 0u) ? CpsrThumbBit : 0u);
    impl_->jit->SetCpsr(cpsr);
}

bool ArmCpu::Step(ExecutionError& error) {
    error = ExecutionError{};

    if (impl_->bus.IsHalted(impl_->id)) {
        if (impl_->bus.HasPendingIrq(impl_->id)) {
            impl_->bus.SetHalted(impl_->id, false);
        } else {
            return true;
        }
    }

    impl_->callbacks.error = &error;
    impl_->callbacks.faulted = false;
    impl_->callbacks.ticks_remaining = 1;

    impl_->jit->ClearHalt(Dynarmic::HaltReason::UserDefined1 | Dynarmic::HaltReason::MemoryAbort |
                          Dynarmic::HaltReason::Step);
    (void)impl_->jit->Step();

    impl_->callbacks.error = nullptr;
    return !impl_->callbacks.faulted;
}

bool ArmCpu::Run(std::uint64_t cycles, ExecutionError& error) {
    error = ExecutionError{};
    if (cycles == 0u) {
        return true;
    }

    if (impl_->bus.IsHalted(impl_->id)) {
        if (impl_->bus.HasPendingIrq(impl_->id)) {
            impl_->bus.SetHalted(impl_->id, false);
        } else {
            return true;
        }
    }

    impl_->callbacks.error = &error;
    impl_->callbacks.faulted = false;
    impl_->callbacks.ticks_remaining = cycles;

    while (impl_->callbacks.ticks_remaining > 0u && !impl_->callbacks.faulted &&
           !impl_->bus.IsHalted(impl_->id)) {
        impl_->jit->ClearHalt(Dynarmic::HaltReason::UserDefined1 |
                              Dynarmic::HaltReason::MemoryAbort | Dynarmic::HaltReason::Step);
        const Dynarmic::HaltReason halt_reason = impl_->jit->Run();
        if (!Dynarmic::Has(halt_reason, Dynarmic::HaltReason::CacheInvalidation)) {
            break;
        }
    }

    impl_->callbacks.error = nullptr;
    return !impl_->callbacks.faulted;
}

void ArmCpu::CheckInterrupt() {
    if (impl_->bus.HasPendingIrq(impl_->id)) {
        impl_->bus.SetHalted(impl_->id, false);
    }
}

void ArmCpu::ClearCache() {
    impl_->jit->ClearCache();
}

void ArmCpu::InvalidateCacheRange(std::uint32_t addr, std::size_t length) {
    impl_->jit->InvalidateCacheRange(addr, length);
}

CpuId ArmCpu::Id() const {
    return impl_->id;
}

std::uint32_t ArmCpu::Pc() const {
    return impl_->jit->Regs()[15];
}

std::uint32_t ArmCpu::Register(std::uint8_t index) const {
    if (index >= 16u) {
        return 0;
    }
    return impl_->jit->Regs()[index];
}

void ArmCpu::SetRegister(std::uint8_t index, std::uint32_t value) {
    if (index >= 16u) {
        return;
    }
    impl_->jit->Regs()[index] = value;
}

std::uint32_t ArmCpu::Cpsr() const {
    return impl_->jit->Cpsr();
}

void ArmCpu::SetCpsr(std::uint32_t value) {
    impl_->jit->SetCpsr(value);
}

} // namespace Emulation::Ds
