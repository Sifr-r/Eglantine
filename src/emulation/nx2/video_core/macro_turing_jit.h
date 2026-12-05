// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

// Eden's Xbyak configuration (its hash maps): every translation unit must see the same one.
#if defined(ARCHITECTURE_x86_64)
#include "common/x64/xbyak.h"
#elif defined(ARCHITECTURE_arm64)
#include <oaknut/code_block.hpp>
#include <oaknut/oaknut.hpp>
#endif

#include "video_core/macro_turing.h"

namespace Tegra {

// x86-64 code for the TU104/GA10x MME: every instruction of the uploaded macro memory compiled
// once (each a block that falls through to the next one, branches and loops through a jump
// table), with the semantics of TuringMacroInterpreter::Execute. Title 1 calls macros ~1.3
// million times a second; the interpreter and the macro memo's lookups were ~10% of its GPU
// thread. Emits (method writes) and register reads call back into C++.
class TuringMacroJit {
public:
    using Word = std::uint32_t;
    using Result = TuringMacroInterpreter::Result;

    /// Emits a batching program buffers before calling `emit` for them in order.
    static constexpr Word EmitBatch = 32;

    struct State {
        std::array<Word, 24> regs;
        Word carry;
        Word method;
        Word increment;
        Word loop_count;
        Word loop_start;
        Word loop_end;
        Word next_pc;
        Word steps;
        Word start;
        Word consumed;
        Word params_size;
        Word fail_pc;
        std::uint8_t end_next;
        std::uint8_t stopped;
        std::uint8_t cancel_end;
        std::uint8_t pad;
        Word scratch_x;
        Word scratch_y;
        const Word* params;
        Word* dram;
        void* user;
        bool (*emit)(State*, Word method, Word value);
        Word (*read)(State*, Word address);
        const std::vector<Word>* fifo;
        Word emit_count;
        Word emit_capacity; ///< Emits buffered before `emit` runs; 0 calls it for each
        std::uint8_t borrowed; ///< `params` is not `fifo`'s until the FIFO holds words
        std::array<Word, 2 * EmitBatch> emit_buffer; ///< (method, value) pairs
    };

    struct Options {
        /// Buffer emits of methods below 0xe00 other than MME_DMA_READ(_FIFOED) (0x157/0x158)
        /// and call `emit` for them in order before a register read, before any other emit, when
        /// the buffer fills and at the end. `emit` must accept every method buffered. Needs a
        /// program prepared with batch_emits.
        bool batch_emits{};
        /// Reuse one State across calls instead of initializing every field.
        bool keep_state{};
    };

    enum Error : Word {
        None = 0,
        FifoUnderflow,
        InvalidSource,
        InvalidDestination,
        UnsupportedExtended,
        InvalidMerge,
        InvalidLoop,
        DataRamReadOutOfBounds,
        DataRamWriteOutOfBounds,
        InvalidOutput,
        UnsupportedEmit,
        OutsideCode,
        StepLimit,
    };

    static std::string_view ErrorText(Word error) {
        constexpr std::array<std::string_view, 13> texts{
            "",
            "parameter FIFO underflow",
            "invalid source register",
            "invalid destination register",
            "unsupported extended operation",
            "invalid merge destination",
            "invalid loop",
            "data RAM read out of bounds",
            "data RAM write out of bounds",
            "invalid output selector",
            "unsupported emitted method",
            "instruction outside uploaded RAM",
            "instruction limit exceeded",
        };
        return error < texts.size() ? texts[error] : "unknown";
    }

    /// Compiles `code` (3 words per instruction) when it differs from what was compiled.
    /// The plain and the batching program are kept apart: callers that share one engine's JIT
    /// (3D macros and compute's front) may want different ones on alternate calls.
    void Prepare(std::span<const Word> code, std::uint64_t generation, bool batch_emits = false) {
        const std::size_t slot = batch_emits ? 1 : 0;
        if (!programs[slot] || generation != compiled_generations[slot]) {
            programs[slot] = std::make_unique<Program>(code, batch_emits);
            compiled_generations[slot] = generation;
            if (!programs[slot]->entry) {
                fallback_codes[slot].assign(code.begin(), code.end());
            } else {
                fallback_codes[slot].clear();
            }
        }
        program = programs[slot].get();
        active_slot = slot;
        compiled_batch = batch_emits;
    }

    [[nodiscard]] bool IsCompiled() const noexcept {
        return program != nullptr && program->entry != nullptr;
    }

    template <typename Read, typename Emit>
    Result Execute(Word start, std::vector<Word>& parameters, std::span<Word> data_ram, Read read,
                   Emit emit) {
        return Execute(start, parameters, {}, data_ram, read, emit, Options{});
    }

    /// `borrowed`: the parameters when they are not in `fifo` (which is empty then). An emit that
    /// appends to `fifo` copies them there first; the program reads from `fifo` from then on.
    template <typename Read, typename Emit>
    Result Execute(Word start, std::vector<Word>& fifo, std::span<const Word> borrowed,
                   std::span<Word> data_ram, Read read, Emit emit, Options options) {
        if (!program || !program->entry) {
            const auto& fallback_code = fallback_codes[active_slot];
            if (fallback_code.empty()) {
                return {false, start, 0, ErrorText(OutsideCode)};
            }
            if (!borrowed.empty() && fifo.empty()) {
                fifo.assign(borrowed.begin(), borrowed.end());
            }
            if (!fallback_interpreter) {
                fallback_interpreter = std::make_unique<TuringMacroInterpreter>();
            }
            const std::size_t dram_words =
                (std::min)(data_ram.size(), fallback_interpreter->dram.size());
            fallback_interpreter->dram.fill(0);
            if (dram_words > 0) {
                std::memcpy(fallback_interpreter->dram.data(), data_ram.data(),
                            dram_words * sizeof(Word));
            }
            fallback_interpreter->active_dram = &fallback_interpreter->dram;
            const auto result =
                fallback_interpreter->Execute(fallback_code, start, fifo, read, emit);
            if (dram_words > 0) {
                std::memcpy(data_ram.data(), fallback_interpreter->dram.data(),
                            dram_words * sizeof(Word));
            }
            return result;
        }
        State local;
        const bool keep = options.keep_state && !kept_busy;
        if (keep && !kept) {
            kept = std::make_unique<State>();
        }
        State& state = keep ? *kept : local;
        state.regs.fill(0);
        state.carry = state.method = state.increment = 0;
        state.loop_count = 0;
        state.consumed = 0;
        state.end_next = state.stopped = 0;
        if (!keep) {
            // A kept State holds these from its last call: none is read before the call writes
            // it. cancel_end and next_pc are set first by every flow instruction, scratch_x/y
            // right before their use, loop_start/loop_end are read only while loop_count is
            // not 0 (only a LOOP sets it, writing both), and nothing writes fail_pc.
            state.loop_start = state.loop_end = 0;
            state.fail_pc = 0;
            state.cancel_end = 0;
        }
        state.start = start;
        state.steps = 1000000;
        const bool borrow = !borrowed.empty() && fifo.empty();
        state.params = borrow ? borrowed.data() : fifo.data();
        state.params_size = static_cast<Word>(borrow ? borrowed.size() : fifo.size());
        state.borrowed = borrow ? 1 : 0;
        state.dram = data_ram.data();
        state.fifo = &fifo;
        state.emit_count = 0;
        state.emit_capacity = options.batch_emits && compiled_batch ? EmitBatch : 0;
        Thunks<Read, Emit> thunks{read, emit};
        state.user = &thunks;
        state.emit = &Thunks<Read, Emit>::CallEmit;
        state.read = &Thunks<Read, Emit>::CallRead;
        kept_busy |= keep;
        const Word error = InvokeEntry(program->entry, &state);
        if (state.emit_count != 0) {
            Thunks<Read, Emit>::Flush(&state);
        }
        if (keep) {
            kept_busy = false;
        }
        if (error == None) {
            return {true, state.fail_pc, state.consumed, {}};
        }
        return {false, state.fail_pc, state.consumed, ErrorText(error)};
    }

private:
#if defined(_MSC_VER)
    __declspec(noinline) __declspec(guard(nocf))
#endif
    static Word InvokeEntry(Word (*entry)(State*), State* state) {
        return entry(state);
    }

    template <typename Read, typename Emit>
    struct Thunks {
        Read& read;
        Emit& emit;
        static void Flush(State* state) {
            Thunks& self = *static_cast<Thunks*>(state->user);
            const Word count = state->emit_count;
            state->emit_count = 0;
            for (Word i = 0; i < count; ++i) {
                self.emit(state->emit_buffer[i * 2], state->emit_buffer[i * 2 + 1]);
            }
        }
        static bool CallEmit(State* state, Word method, Word value) {
            if (state->emit_count != 0) {
                Flush(state);
            }
            const bool ok = static_cast<Thunks*>(state->user)->emit(method, value);
            // MME_DMA_READ_FIFOED appends to the FIFO from inside the emit.
            if (!state->borrowed || !state->fifo->empty()) {
                state->params = state->fifo->data();
                state->params_size = static_cast<Word>(state->fifo->size());
            }
            return ok;
        }
        static Word CallRead(State* state, Word address) {
            if (state->emit_count != 0) {
                Flush(state);
            }
            return static_cast<Thunks*>(state->user)->read(address);
        }
    };

#if defined(ARCHITECTURE_x86_64)
    struct Program : Xbyak::CodeGenerator {
        explicit Program(std::span<const Word> code, bool batch_emits_)
            : Xbyak::CodeGenerator(1 << 20, Xbyak::AutoGrow), batch_emits{batch_emits_} {
            try {
                Generate(code);
                ready();
                entry = getCode<Word (*)(State*)>();
            } catch (const Xbyak::Error&) {
                entry = nullptr;
            }
        }

        Word (*entry)(State*) = nullptr;

    private:
        using Decoded = TuringMacroInterpreter::Decoded;
#ifdef _WIN32
        const Xbyak::Reg64 arg0 = rcx, arg1 = rdx, arg2 = r8;
#else
        const Xbyak::Reg64 arg0 = rdi, arg1 = rsi, arg2 = rdx;
#endif
        // rbx: State*; r12d/r13d: the instruction's FIFO loads; r14d/r15d: its ALU results.
        const Xbyak::Reg64 st = rbx;

        static constexpr std::size_t RegOffset(Word reg) {
            return offsetof(State, regs) + reg * sizeof(Word);
        }

        void Generate(std::span<const Word> code) {
            const Word count = static_cast<Word>(code.size() / 3);
            labels.resize(count);
            std::vector<Decoded> decoded(count);
            for (Word pc = 0; pc < count; ++pc) {
                decoded[pc] = TuringMacroInterpreter::Decode(
                    {code[pc * 3 + 2], code[pc * 3 + 1], code[pc * 3]});
            }
            Analyze(decoded);
            push(rbx); push(rbp); push(r12); push(r13); push(r14); push(r15);
            sub(rsp, 40);
            mov(st, arg0);
            mov(eax, dword[st + offsetof(State, start)]);
            cmp(eax, count);
            jae(fail_outside, T_NEAR);
            lea(rcx, ptr[rip + table]);
            jmp(ptr[rcx + rax * 8]);

            for (Word pc = 0; pc < count; ++pc) {
                L(labels[pc]);
                Instruction(pc, count, decoded[pc]);
            }

            // Dispatch on eax (the next pc). Every backward edge comes through here, so the
            // instruction limit is counted here.
            L(dispatch);
            sub(dword[st + offsetof(State, steps)], 1);
            jz(fail_steps, T_NEAR);
            cmp(eax, count);
            jae(fail_outside, T_NEAR);
            lea(rcx, ptr[rip + table]);
            jmp(ptr[rcx + rax * 8]);

            L(success);
            xor_(eax, eax);
            L(leave);
            add(rsp, 40);
            pop(r15); pop(r14); pop(r13); pop(r12); pop(rbp); pop(rbx);
            ret();
            const auto fail_with = [&](Xbyak::Label& label, Word error) {
                L(label);
                mov(eax, error);
                jmp(leave, T_NEAR);
            };
            fail_with(fail_underflow, FifoUnderflow);
            fail_with(fail_source, InvalidSource);
            fail_with(fail_destination, InvalidDestination);
            fail_with(fail_extended, UnsupportedExtended);
            fail_with(fail_merge, InvalidMerge);
            fail_with(fail_loop, InvalidLoop);
            fail_with(fail_dread, DataRamReadOutOfBounds);
            fail_with(fail_dwrite, DataRamWriteOutOfBounds);
            fail_with(fail_output, InvalidOutput);
            fail_with(fail_emit, UnsupportedEmit);
            fail_with(fail_outside, OutsideCode);
            fail_with(fail_steps, StepLimit);

            align(8);
            L(table);
            for (Word pc = 0; pc < count; ++pc) {
                putL(labels[pc]);
            }
        }

        // Loads MME register `reg` (as an operand of `lane`) into `dst`.
        void Get(const Xbyak::Reg32& dst, const Decoded& d, Word reg, Word lane) {
            if (reg < 24) {
                mov(dst, dword[st + RegOffset(reg)]);
                return;
            }
            switch (reg) {
            case 24: xor_(dst, dst); return;
            case 25: mov(dst, Word(std::int32_t(std::int16_t(d.imm[lane])))); return;
            case 26: mov(dst, Word(std::int32_t(std::int16_t(d.imm[1 - lane])))); return;
            case 27: mov(dst, (d.imm[0] << 16) | d.imm[1]); return;
            case 28: mov(dst, r12d); return;
            case 29: mov(dst, r13d); return;
            default: jmp(fail_source, T_NEAR); return;
            }
        }

        static bool IsFlow(Word op) {
            return op >= 23 && op <= 29;
        }

        // Where a loop can end (its back edge is checked only there) and which instructions can
        // run right after an END (only those check for the end of the macro).
        void Analyze(const std::vector<Decoded>& decoded) {
            const Word count = static_cast<Word>(decoded.size());
            loop_end.assign(count, false);
            after_end.assign(count, false);
            std::vector<Word> loop_starts_of_end(count, ~0U);
            const auto mark = [&](std::vector<bool>& set, std::int64_t pc) {
                if (pc >= 0 && pc < count) set[static_cast<std::size_t>(pc)] = true;
            };
            for (Word pc = 0; pc < count; ++pc) {
                for (Word lane = 0; lane < 2; ++lane) {
                    const Decoded& d = decoded[pc];
                    if (d.op[lane] == 23 && d.imm[lane] >= 2 && pc + d.imm[lane] - 1 < count) {
                        loop_end[pc + d.imm[lane] - 1] = true;
                    }
                }
            }
            for (Word pc = 0; pc < count; ++pc) {
                const Decoded& d = decoded[pc];
                if (!d.end) continue;
                mark(after_end, std::int64_t{pc} + 1);
                for (Word lane = 0; lane < 2; ++lane) {
                    const Word imm = d.imm[lane];
                    switch (d.op[lane]) {
                    case 23: mark(after_end, std::int64_t{pc} + imm); break;
                    case 24: mark(after_end, std::int64_t{pc} + (imm & 0x7fff)); break;
                    case 25: case 26: case 27: case 28: case 29:
                        mark(after_end, std::int64_t{pc} + (std::int32_t(imm << 19) >> 19));
                        break;
                    default: break;
                    }
                }
            }
            // An END at a loop's last instruction can be followed by the loop's second one.
            for (Word pc = 0; pc < count; ++pc) {
                for (Word lane = 0; lane < 2; ++lane) {
                    const Decoded& d = decoded[pc];
                    if (d.op[lane] == 23 && d.imm[lane] >= 2) {
                        const Word end = pc + d.imm[lane] - 1;
                        if (end < count && decoded[end].end) mark(after_end, std::int64_t{pc} + 1);
                    }
                }
            }
        }

        void Instruction(Word pc, Word count, const Decoded& d) {
            // FIFO loads, in lane order.
            for (Word i = 0; i < 2; ++i) {
                const Xbyak::Reg32 load = i == 0 ? r12d : r13d;
                if (!d.load[i]) {
                    xor_(load, load);
                    continue;
                }
                mov(eax, dword[st + offsetof(State, consumed)]);
                cmp(eax, dword[st + offsetof(State, params_size)]);
                jae(fail_underflow, T_NEAR);
                mov(rcx, qword[st + offsetof(State, params)]);
                mov(load, dword[rcx + rax * 4]);
                inc(eax);
                mov(dword[st + offsetof(State, consumed)], eax);
            }
            if (!d.pred_mode) {
                Body(pc, count, d, 15);
                return;
            }
            Xbyak::Label when_false;
            Get(eax, d, d.pred_reg, 0);
            test(eax, eax);
            jz(when_false, T_NEAR);
            Body(pc, count, d, d.mask_true);
            L(when_false);
            Body(pc, count, d, d.mask_false);
        }

        void Body(Word pc, Word count, const Decoded& d, Word mask) {
            // An inactive lane's result reads as 0 when an output selects it.
            for (Word lane = 0; lane < 2; ++lane) {
                if (mask & (1U << lane)) continue;
                bool selected = false;
                for (Word out = 0; out < 2; ++out) {
                    if (!(mask & (4U << out))) continue;
                    selected |= d.out_method[out] == lane + 1 || d.out_emit[out] == lane + 1;
                }
                if (selected) {
                    xor_(lane == 0 ? r14d : r15d, lane == 0 ? r14d : r15d);
                }
            }
            const bool flow = ((mask & 1) && IsFlow(d.op[0])) || ((mask & 2) && IsFlow(d.op[1]));
            if (flow) {
                mov(dword[st + offsetof(State, next_pc)], pc + 1);
                mov(byte[st + offsetof(State, cancel_end)], 0);
            }
            // Lane 1's operands are read before lane 0 commits its destination (or calls out).
            const bool lane0_active = (mask & 1) != 0;
            const bool early_operands =
                (mask & 2) && lane0_active &&
                (d.op[0] == 22 || (d.dst[0] < 24 && (d.dst[0] == d.src_a[1] || d.dst[0] == d.src_b[1])));
            if (early_operands) {
                Get(eax, d, d.src_a[1], 1);
                mov(dword[st + offsetof(State, scratch_x)], eax);
                Get(eax, d, d.src_b[1], 1);
                mov(dword[st + offsetof(State, scratch_y)], eax);
            }
            for (Word lane = 0; lane < 2; ++lane) {
                if (!(mask & (1U << lane))) {
                    continue;
                }
                if (lane == 1 && early_operands) {
                    mov(ecx, dword[st + offsetof(State, scratch_x)]);
                    mov(edx, dword[st + offsetof(State, scratch_y)]);
                } else {
                    Get(ecx, d, d.src_a[lane], lane);
                    Get(edx, d, d.src_b[lane], lane);
                }
                Lane(pc, d, lane);
                // eax holds the lane's value.
                mov(lane == 0 ? r14d : r15d, eax);
                if (d.dst[lane] < 24) {
                    mov(dword[st + RegOffset(d.dst[lane])], eax);
                } else if (d.dst[lane] != 24) {
                    jmp(fail_destination, T_NEAR);
                }
            }
            for (Word lane = 0; lane < 2; ++lane) {
                if (!(mask & (4U << lane))) {
                    continue;
                }
                if (d.out_method[lane]) {
                    Output(eax, d, d.out_method[lane]);
                    mov(ecx, eax);
                    and_(ecx, 0xfff);
                    mov(dword[st + offsetof(State, method)], ecx);
                    shr(eax, 12);
                    and_(eax, 15);
                    mov(dword[st + offsetof(State, increment)], eax);
                }
                if (d.out_emit[lane]) {
                    Output(eax, d, d.out_emit[lane]);
                    Xbyak::Label call_emit, emitted;
                    if (batch_emits) {
                        // Into the buffer unless it is full or the method is one the macro
                        // sees the effect of (DMA reads) or one `emit` may refuse.
                        mov(ecx, dword[st + offsetof(State, method)]);
                        mov(edx, dword[st + offsetof(State, emit_count)]);
                        cmp(edx, dword[st + offsetof(State, emit_capacity)]);
                        jae(call_emit);
                        cmp(ecx, 0xe00);
                        jae(call_emit);
                        mov(r8d, ecx);
                        sub(r8d, 0x157);
                        cmp(r8d, 1);
                        jbe(call_emit);
                        mov(dword[st + rdx * 8 + offsetof(State, emit_buffer)], ecx);
                        mov(dword[st + rdx * 8 + (offsetof(State, emit_buffer) + 4)], eax);
                        inc(edx);
                        mov(dword[st + offsetof(State, emit_count)], edx);
                        jmp(emitted, T_NEAR);
                        L(call_emit);
                    }
                    mov(arg2.cvt32(), eax);
                    mov(arg1.cvt32(), dword[st + offsetof(State, method)]);
                    mov(arg0, st);
                    call(ptr[st + offsetof(State, emit)]);
                    test(al, al);
                    jz(fail_emit, T_NEAR);
                    if (batch_emits) {
                        L(emitted);
                    }
                    mov(eax, dword[st + offsetof(State, increment)]);
                    add(dword[st + offsetof(State, method)], eax);
                }
            }
            // An END in the previous instruction ends the macro after this one.
            if (after_end[pc]) {
                cmp(byte[st + offsetof(State, end_next)], 0);
                jne(success, T_NEAR);
            }
            if (flow) {
                cmp(byte[st + offsetof(State, stopped)], 0);
                jne(success, T_NEAR);
            }
            if (d.end) {
                if (flow) {
                    mov(al, byte[st + offsetof(State, cancel_end)]);
                    xor_(al, 1);
                    mov(byte[st + offsetof(State, end_next)], al);
                } else {
                    mov(byte[st + offsetof(State, end_next)], 1);
                }
            }
            if (loop_end[pc]) {
                Xbyak::Label no_loop;
                mov(eax, dword[st + offsetof(State, loop_count)]);
                test(eax, eax);
                jz(no_loop);
                cmp(dword[st + offsetof(State, loop_end)], pc);
                jne(no_loop);
                dec(dword[st + offsetof(State, loop_count)]);
                mov(eax, dword[st + offsetof(State, loop_start)]);
                inc(eax);
                jmp(dispatch, T_NEAR);
                L(no_loop);
            }
            if (flow) {
                mov(eax, dword[st + offsetof(State, next_pc)]);
                if (pc + 1 < count) {
                    cmp(eax, pc + 1);
                    jne(dispatch, T_NEAR);
                    jmp(labels[pc + 1], T_NEAR);
                } else {
                    jmp(dispatch, T_NEAR);
                }
            } else if (pc + 1 < count) {
                jmp(labels[pc + 1], T_NEAR);
            } else {
                jmp(fail_outside, T_NEAR);
            }
        }

        void Output(const Xbyak::Reg32& dst, const Decoded& d, Word selector) {
            switch (selector) {
            case 1: mov(dst, r14d); return;
            case 2: mov(dst, r15d); return;
            case 3: mov(dst, r12d); return;
            case 4: mov(dst, r13d); return;
            case 5: mov(dst, d.imm[0]); return;
            case 6: mov(dst, d.imm[1]); return;
            case 8: mov(dst, d.imm[0] >> 12); return;
            case 9: mov(dst, d.imm[1] >> 12); return;
            case 10: mov(dst, (d.imm[0] << 16) | d.imm[1]); return;
            default: jmp(fail_output, T_NEAR); return;
            }
        }

        // ecx = x, edx = y; leaves the value in eax.
        void Compare(Word op) {
            cmp(ecx, edx);
            switch (op) {
            case 17: case 25: setl(al); break;
            case 18: case 26: setb(al); break;
            case 19: case 27: setle(al); break;
            case 20: case 28: setbe(al); break;
            default: sete(al); break;
            }
            movzx(eax, al);
        }

        void Lane(Word pc, const Decoded& d, Word lane) {
            const Word imm = d.imm[lane];
            const Word op = d.op[lane];
            switch (op) {
            case 0:
                mov(eax, ecx);
                add(eax, edx);
                setc(r8b);
                movzx(r8d, r8b);
                mov(dword[st + offsetof(State, carry)], r8d);
                return;
            case 1:
                lea(eax, ptr[rcx + rdx]);
                add(eax, dword[st + offsetof(State, carry)]);
                return;
            case 2:
                mov(eax, ecx);
                sub(eax, edx);
                setc(r8b);
                movzx(r8d, r8b);
                mov(dword[st + offsetof(State, carry)], r8d);
                return;
            case 3:
                mov(eax, ecx);
                sub(eax, edx);
                sub(eax, dword[st + offsetof(State, carry)]);
                return;
            case 4:
                movsxd(rax, ecx);
                movsxd(rdx, edx);
                imul(rax, rdx);
                mov(rcx, rax);
                shr(rcx, 32);
                mov(dword[st + offsetof(State, carry)], ecx);
                return;
            case 6:
                mov(eax, ecx);
                mov(edx, edx);
                imul(rax, rdx);
                mov(rcx, rax);
                shr(rcx, 32);
                mov(dword[st + offsetof(State, carry)], ecx);
                return;
            case 5:
                mov(eax, dword[st + offsetof(State, carry)]);
                return;
            case 7:
                cmp(ecx, 0x1000);
                jne(fail_extended, T_NEAR);
                xor_(eax, eax);
                return;
            case 8: {
                Xbyak::Label zero, done;
                test(ecx, ecx);
                jz(zero);
                bsr(eax, ecx);
                xor_(eax, 31);
                jmp(done);
                L(zero);
                mov(eax, 32);
                L(done);
                return;
            }
            case 9:
                mov(eax, ecx);
                mov(ecx, edx);
                and_(ecx, 31);
                shl(eax, cl);
                return;
            case 10:
                mov(eax, ecx);
                mov(ecx, edx);
                and_(ecx, 31);
                shr(eax, cl);
                return;
            case 11:
                mov(eax, ecx);
                mov(ecx, edx);
                and_(ecx, 31);
                sar(eax, cl);
                return;
            case 12: mov(eax, ecx); and_(eax, edx); return;
            case 13: mov(eax, ecx); and_(eax, edx); not_(eax); return;
            case 14: mov(eax, ecx); or_(eax, edx); return;
            case 15: mov(eax, ecx); xor_(eax, edx); return;
            case 16: {
                const Word dest = (imm >> 10) & 63, bit_count = (imm >> 5) & 31;
                const Word source = imm & 31;
                if (dest >= 32) {
                    jmp(fail_merge, T_NEAR);
                    return;
                }
                const Word bits_mask = (1U << bit_count) - 1;
                mov(eax, ecx);
                and_(eax, ~(bits_mask << dest));
                shr(edx, source);
                and_(edx, bits_mask);
                shl(edx, dest);
                or_(eax, edx);
                return;
            }
            case 17: case 18: case 19: case 20: case 21:
                Compare(op);
                neg(eax);
                return;
            case 22:
                lea(eax, ptr[rcx + rdx]);
                and_(eax, 0xffff);
                mov(arg1.cvt32(), eax);
                mov(arg0, st);
                call(ptr[st + offsetof(State, read)]);
                return;
            case 23: {
                if (imm < 2) {
                    jmp(fail_loop, T_NEAR);
                    return;
                }
                Xbyak::Label skip, done;
                cmp(dword[st + offsetof(State, loop_count)], 0);
                jne(fail_loop, T_NEAR);
                test(ecx, ecx);
                jz(skip);
                dec(ecx);
                mov(dword[st + offsetof(State, loop_count)], ecx);
                mov(dword[st + offsetof(State, loop_start)], pc);
                mov(dword[st + offsetof(State, loop_end)], pc + imm - 1);
                jmp(done);
                L(skip);
                mov(dword[st + offsetof(State, next_pc)], pc + imm);
                L(done);
                xor_(eax, eax);
                return;
            }
            case 24:
                mov(dword[st + offsetof(State, next_pc)], pc + (imm & 0x7fff));
                xor_(eax, eax);
                return;
            case 25: case 26: case 27: case 28: case 29: {
                Xbyak::Label not_taken;
                Compare(op);
                cmp(eax, (imm & 0x8000) ? 1 : 0);
                jne(not_taken);
                const auto offset = std::int32_t(imm << 19) >> 19;
                if (offset == -4096) {
                    mov(byte[st + offsetof(State, stopped)], 1);
                } else {
                    mov(dword[st + offsetof(State, next_pc)], Word(std::int32_t(pc) + offset));
                    mov(byte[st + offsetof(State, cancel_end)], (imm & 0x4000) ? 1 : 0);
                }
                L(not_taken);
                xor_(eax, eax);
                return;
            }
            case 30:
                cmp(ecx, 0xc00);
                jae(fail_dread, T_NEAR);
                mov(rax, qword[st + offsetof(State, dram)]);
                mov(eax, dword[rax + rcx * 4]);
                return;
            case 31:
                cmp(ecx, 0xc00);
                jae(fail_dwrite, T_NEAR);
                mov(rax, qword[st + offsetof(State, dram)]);
                mov(dword[rax + rcx * 4], edx);
                xor_(eax, eax);
                return;
            default:
                xor_(eax, eax);
                return;
            }
        }

        bool batch_emits{};
        std::vector<Xbyak::Label> labels;
        std::vector<bool> loop_end, after_end;
        Xbyak::Label table, dispatch, success, leave;
        Xbyak::Label fail_underflow, fail_source, fail_destination, fail_extended, fail_merge,
            fail_loop, fail_dread, fail_dwrite, fail_output, fail_emit, fail_outside, fail_steps;
    };
#elif defined(ARCHITECTURE_arm64)
    struct Program {
        // ARM64 conditional branches (B.cond/CBZ/CBNZ) and ADR have a +/- 1 MiB PC-relative range.
        // Emit into a dynamically growing VectorCodeGenerator first so oversized guest macros can
        // never overflow an executable buffer, then copy into an exact-sized CodeBlock or bail out
        // cleanly (entry = nullptr) so TuringMacroJit::Execute falls back to the interpreter.
        static constexpr std::size_t MaxCodeBytes = 16U << 20;

        explicit Program(std::span<const Word> code_words, bool batch_emits_)
            : code{code_buf}, batch_emits{batch_emits_} {
            try {
                const std::size_t reserve_bytes =
                    (std::min)(code_words.size() * 16, std::size_t{1U << 20});
                code_buf.reserve(reserve_bytes / sizeof(std::uint32_t));
                if (!Generate(code_words)) {
                    code_buf.clear();
                    code_buf.shrink_to_fit();
                    return;
                }
                const std::size_t byte_size = code_buf.size() * sizeof(std::uint32_t);
                if (byte_size == 0 || byte_size > MaxCodeBytes) {
                    code_buf.clear();
                    code_buf.shrink_to_fit();
                    return;
                }
                const std::size_t alloc_size = (byte_size + 0x3FFFU) & ~std::size_t{0x3FFFU};
                mem = std::make_unique<oaknut::CodeBlock>(alloc_size);
                mem->unprotect();
                std::memcpy(mem->ptr(), code_buf.data(), byte_size);
                mem->protect();
                mem->invalidate_all();
                entry = reinterpret_cast<Word (*)(State*)>(mem->ptr());
                code_buf.clear();
                code_buf.shrink_to_fit();
            } catch (const oaknut::OaknutException&) {
                mem.reset();
                entry = nullptr;
                code_buf.clear();
                code_buf.shrink_to_fit();
            }
        }

        Word (*entry)(State*) = nullptr;

    private:
        using Decoded = TuringMacroInterpreter::Decoded;
        static constexpr oaknut::XReg st{19};
        static constexpr oaknut::WReg load0{20};
        static constexpr oaknut::WReg load1{21};
        static constexpr oaknut::WReg res0{22};
        static constexpr oaknut::WReg res1{23};

        static constexpr std::size_t RegOffset(Word reg) {
            return offsetof(State, regs) + reg * sizeof(Word);
        }

        void CmpImm32(oaknut::WReg lhs, Word imm) {
            using namespace oaknut::util;
            if (imm <= 4095) {
                code.CMP(lhs, imm);
            } else {
                code.MOV(W5, imm);
                code.CMP(lhs, W5);
            }
        }

        bool Generate(std::span<const Word> code_words) {
            using namespace oaknut::util;
            const Word count = static_cast<Word>(code_words.size() / 3);
            labels.resize(count);
            std::vector<Decoded> decoded(count);
            for (Word pc = 0; pc < count; ++pc) {
                decoded[pc] = TuringMacroInterpreter::Decode(
                    {code_words[pc * 3 + 2], code_words[pc * 3 + 1], code_words[pc * 3]});
            }
            Analyze(decoded);

            code.STP(X29, X30, SP, PRE_INDEXED, -64);
            code.STP(X19, X20, SP, 16);
            code.STP(X21, X22, SP, 32);
            code.STP(X23, X24, SP, 48);
            code.MOV(X29, SP);
            code.MOV(st, X0);
            code.LDR(W0, st, offsetof(State, start));
            CmpImm32(W0, count);
            code.B(CS, fail_outside);
            code.ADR(X3, table);
            code.LSL(X4, X0, 2);
            code.ADD(X3, X3, X4);
            code.BR(X3);

            for (Word pc = 0; pc < count; ++pc) {
                if (code_buf.size() * sizeof(std::uint32_t) >= MaxCodeBytes) {
                    return false;
                }
                code.l(labels[pc]);
                Instruction(pc, count, decoded[pc]);
            }

            // Dispatch on w0 (the next pc). Every backward edge comes through here, so the
            // instruction limit is counted here.
            code.l(dispatch);
            code.LDR(W3, st, offsetof(State, steps));
            code.SUBS(W3, W3, 1);
            code.STR(W3, st, offsetof(State, steps));
            code.B(EQ, fail_steps);
            CmpImm32(W0, count);
            code.B(CS, fail_outside);
            code.ADR(X3, table);
            code.LSL(X4, X0, 2);
            code.ADD(X3, X3, X4);
            code.BR(X3);

            code.l(success);
            code.MOV(W0, 0);
            code.l(leave);
            code.LDP(X23, X24, SP, 48);
            code.LDP(X21, X22, SP, 32);
            code.LDP(X19, X20, SP, 16);
            code.LDP(X29, X30, SP, POST_INDEXED, 64);
            code.RET();

            const auto fail_with = [&](oaknut::Label& label, Word error) {
                code.l(label);
                code.MOV(W0, error);
                code.B(leave);
            };
            fail_with(fail_underflow, FifoUnderflow);
            fail_with(fail_source, InvalidSource);
            fail_with(fail_destination, InvalidDestination);
            fail_with(fail_extended, UnsupportedExtended);
            fail_with(fail_merge, InvalidMerge);
            fail_with(fail_loop, InvalidLoop);
            fail_with(fail_dread, DataRamReadOutOfBounds);
            fail_with(fail_dwrite, DataRamWriteOutOfBounds);
            fail_with(fail_output, InvalidOutput);
            fail_with(fail_emit, UnsupportedEmit);
            fail_with(fail_outside, OutsideCode);
            fail_with(fail_steps, StepLimit);

            const std::size_t table_bytes = static_cast<std::size_t>(count) * sizeof(std::uint32_t);
            if (code_buf.size() * sizeof(std::uint32_t) + table_bytes > MaxCodeBytes) {
                return false;
            }
            code.align(4);
            code.l(table);
            for (Word pc = 0; pc < count; ++pc) {
                code.B(labels[pc]);
            }
            return true;
        }

        // Loads MME register `reg` (as an operand of `lane`) into `dst`.
        void Get(oaknut::WReg dst, const Decoded& d, Word reg, Word lane) {
            if (reg < 24) {
                code.LDR(dst, st, RegOffset(reg));
                return;
            }
            switch (reg) {
            case 24: code.MOV(dst, 0); return;
            case 25: code.MOV(dst, Word(std::int32_t(std::int16_t(d.imm[lane])))); return;
            case 26: code.MOV(dst, Word(std::int32_t(std::int16_t(d.imm[1 - lane])))); return;
            case 27: code.MOV(dst, (d.imm[0] << 16) | d.imm[1]); return;
            case 28: code.MOV(dst, load0); return;
            case 29: code.MOV(dst, load1); return;
            default: code.B(fail_source); return;
            }
        }

        static bool IsFlow(Word op) {
            return op >= 23 && op <= 29;
        }

        void Analyze(const std::vector<Decoded>& decoded) {
            const Word count = static_cast<Word>(decoded.size());
            loop_end.assign(count, false);
            after_end.assign(count, false);
            const auto mark = [&](std::vector<bool>& set, std::int64_t pc) {
                if (pc >= 0 && pc < count) set[static_cast<std::size_t>(pc)] = true;
            };
            for (Word pc = 0; pc < count; ++pc) {
                for (Word lane = 0; lane < 2; ++lane) {
                    const Decoded& d = decoded[pc];
                    if (d.op[lane] == 23 && d.imm[lane] >= 2 && pc + d.imm[lane] - 1 < count) {
                        loop_end[pc + d.imm[lane] - 1] = true;
                    }
                }
            }
            for (Word pc = 0; pc < count; ++pc) {
                const Decoded& d = decoded[pc];
                if (!d.end) continue;
                mark(after_end, std::int64_t{pc} + 1);
                for (Word lane = 0; lane < 2; ++lane) {
                    const Word imm = d.imm[lane];
                    switch (d.op[lane]) {
                    case 23: mark(after_end, std::int64_t{pc} + imm); break;
                    case 24: mark(after_end, std::int64_t{pc} + (imm & 0x7fff)); break;
                    case 25: case 26: case 27: case 28: case 29:
                        mark(after_end, std::int64_t{pc} + (std::int32_t(imm << 19) >> 19));
                        break;
                    default: break;
                    }
                }
            }
            for (Word pc = 0; pc < count; ++pc) {
                for (Word lane = 0; lane < 2; ++lane) {
                    const Decoded& d = decoded[pc];
                    if (d.op[lane] == 23 && d.imm[lane] >= 2) {
                        const Word end = pc + d.imm[lane] - 1;
                        if (end < count && decoded[end].end) mark(after_end, std::int64_t{pc} + 1);
                    }
                }
            }
        }

        void Instruction(Word pc, Word count, const Decoded& d) {
            using namespace oaknut::util;
            for (Word i = 0; i < 2; ++i) {
                const oaknut::WReg load = i == 0 ? load0 : load1;
                if (!d.load[i]) {
                    code.MOV(load, 0);
                    continue;
                }
                code.LDR(W0, st, offsetof(State, consumed));
                code.LDR(W3, st, offsetof(State, params_size));
                code.CMP(W0, W3);
                code.B(CS, fail_underflow);
                code.LDR(X4, st, offsetof(State, params));
                code.LSL(X5, X0, 2);
                code.ADD(X4, X4, X5);
                code.LDR(load, X4);
                code.ADD(W0, W0, 1);
                code.STR(W0, st, offsetof(State, consumed));
            }
            if (!d.pred_mode) {
                Body(pc, count, d, 15);
                return;
            }
            oaknut::Label when_false;
            Get(W0, d, d.pred_reg, 0);
            code.CBZ(W0, when_false);
            Body(pc, count, d, d.mask_true);
            code.l(when_false);
            Body(pc, count, d, d.mask_false);
        }

        void Body(Word pc, Word count, const Decoded& d, Word mask) {
            using namespace oaknut::util;
            for (Word lane = 0; lane < 2; ++lane) {
                if ((mask & (1U << lane)) != 0) continue;
                bool selected = false;
                for (Word out = 0; out < 2; ++out) {
                    if ((mask & (4U << out)) == 0) continue;
                    selected |= d.out_method[out] == lane + 1 || d.out_emit[out] == lane + 1;
                }
                if (selected) {
                    code.MOV(lane == 0 ? res0 : res1, 0);
                }
            }
            const bool flow =
                (((mask & 1) != 0) && IsFlow(d.op[0])) || (((mask & 2) != 0) && IsFlow(d.op[1]));
            if (flow) {
                code.MOV(W3, pc + 1);
                code.STR(W3, st, offsetof(State, next_pc));
                code.STRB(WZR, st, offsetof(State, cancel_end));
            }
            const bool lane0_active = (mask & 1) != 0;
            const bool early_operands =
                ((mask & 2) != 0) && lane0_active &&
                (d.op[0] == 22 || (d.dst[0] < 24 && (d.dst[0] == d.src_a[1] || d.dst[0] == d.src_b[1])));
            if (early_operands) {
                Get(W0, d, d.src_a[1], 1);
                code.STR(W0, st, offsetof(State, scratch_x));
                Get(W0, d, d.src_b[1], 1);
                code.STR(W0, st, offsetof(State, scratch_y));
            }
            for (Word lane = 0; lane < 2; ++lane) {
                if ((mask & (1U << lane)) == 0) {
                    continue;
                }
                if (lane == 1 && early_operands) {
                    code.LDR(W1, st, offsetof(State, scratch_x));
                    code.LDR(W2, st, offsetof(State, scratch_y));
                } else {
                    Get(W1, d, d.src_a[lane], lane);
                    Get(W2, d, d.src_b[lane], lane);
                }
                Lane(pc, d, lane);
                // w0 holds the lane's value.
                code.MOV(lane == 0 ? res0 : res1, W0);
                if (d.dst[lane] < 24) {
                    code.STR(W0, st, RegOffset(d.dst[lane]));
                } else if (d.dst[lane] != 24) {
                    code.B(fail_destination);
                }
            }
            for (Word lane = 0; lane < 2; ++lane) {
                if ((mask & (4U << lane)) == 0) {
                    continue;
                }
                if (d.out_method[lane]) {
                    Output(W0, d, d.out_method[lane]);
                    code.AND(W1, W0, 0xfff);
                    code.STR(W1, st, offsetof(State, method));
                    code.LSR(W0, W0, 12);
                    code.AND(W0, W0, 15);
                    code.STR(W0, st, offsetof(State, increment));
                }
                if (d.out_emit[lane]) {
                    Output(W0, d, d.out_emit[lane]);
                    oaknut::Label call_emit, emitted;
                    if (batch_emits) {
                        code.LDR(W1, st, offsetof(State, method));
                        code.LDR(W2, st, offsetof(State, emit_count));
                        code.LDR(W3, st, offsetof(State, emit_capacity));
                        code.CMP(W2, W3);
                        code.B(CS, call_emit);
                        code.CMP(W1, 0xe00);
                        code.B(CS, call_emit);
                        code.SUB(W3, W1, 0x157);
                        code.CMP(W3, 1);
                        code.B(LS, call_emit);
                        code.MOV(W2, W2);
                        code.ADD(X4, st, offsetof(State, emit_buffer));
                        code.LSL(X3, X2, 3);
                        code.ADD(X4, X4, X3);
                        code.STR(W1, X4, 0);
                        code.STR(W0, X4, 4);
                        code.ADD(W2, W2, 1);
                        code.STR(W2, st, offsetof(State, emit_count));
                        code.B(emitted);
                        code.l(call_emit);
                    }
                    code.MOV(W2, W0);
                    code.LDR(W1, st, offsetof(State, method));
                    code.MOV(X0, st);
                    code.LDR(X3, st, offsetof(State, emit));
                    code.BLR(X3);
                    code.TST(W0, 0xff);
                    code.B(EQ, fail_emit);
                    if (batch_emits) {
                        code.l(emitted);
                    }
                    code.LDR(W0, st, offsetof(State, increment));
                    code.LDR(W1, st, offsetof(State, method));
                    code.ADD(W1, W1, W0);
                    code.STR(W1, st, offsetof(State, method));
                }
            }
            if (after_end[pc]) {
                code.LDRB(W3, st, offsetof(State, end_next));
                code.CBNZ(W3, success);
            }
            if (flow) {
                code.LDRB(W3, st, offsetof(State, stopped));
                code.CBNZ(W3, success);
            }
            if (d.end) {
                if (flow) {
                    code.LDRB(W0, st, offsetof(State, cancel_end));
                    code.EOR(W0, W0, 1);
                    code.STRB(W0, st, offsetof(State, end_next));
                } else {
                    code.MOV(W0, 1);
                    code.STRB(W0, st, offsetof(State, end_next));
                }
            }
            if (loop_end[pc]) {
                oaknut::Label no_loop;
                code.LDR(W0, st, offsetof(State, loop_count));
                code.CBZ(W0, no_loop);
                code.LDR(W3, st, offsetof(State, loop_end));
                CmpImm32(W3, pc);
                code.B(NE, no_loop);
                code.SUB(W0, W0, 1);
                code.STR(W0, st, offsetof(State, loop_count));
                code.LDR(W0, st, offsetof(State, loop_start));
                code.ADD(W0, W0, 1);
                code.B(dispatch);
                code.l(no_loop);
            }
            if (flow) {
                code.LDR(W0, st, offsetof(State, next_pc));
                if (pc + 1 < count) {
                    CmpImm32(W0, pc + 1);
                    code.B(NE, dispatch);
                    code.B(labels[pc + 1]);
                } else {
                    code.B(dispatch);
                }
            } else if (pc + 1 < count) {
                code.B(labels[pc + 1]);
            } else {
                code.B(fail_outside);
            }
        }

        void Output(oaknut::WReg dst, const Decoded& d, Word selector) {
            switch (selector) {
            case 1: code.MOV(dst, res0); return;
            case 2: code.MOV(dst, res1); return;
            case 3: code.MOV(dst, load0); return;
            case 4: code.MOV(dst, load1); return;
            case 5: code.MOV(dst, d.imm[0]); return;
            case 6: code.MOV(dst, d.imm[1]); return;
            case 8: code.MOV(dst, d.imm[0] >> 12); return;
            case 9: code.MOV(dst, d.imm[1] >> 12); return;
            case 10: code.MOV(dst, (d.imm[0] << 16) | d.imm[1]); return;
            default: code.B(fail_output); return;
            }
        }

        // w1 = x, w2 = y; leaves the result (0 or 1) in w0.
        void Compare(Word op) {
            using namespace oaknut::util;
            code.CMP(W1, W2);
            switch (op) {
            case 17: case 25: code.CSET(W0, LT); break;
            case 18: case 26: code.CSET(W0, CC); break;
            case 19: case 27: code.CSET(W0, LE); break;
            case 20: case 28: code.CSET(W0, LS); break;
            default: code.CSET(W0, EQ); break;
            }
        }

        void Lane(Word pc, const Decoded& d, Word lane) {
            using namespace oaknut::util;
            const Word imm = d.imm[lane];
            const Word op = d.op[lane];
            switch (op) {
            case 0:
                code.ADDS(W0, W1, W2);
                code.CSET(W3, CS);
                code.STR(W3, st, offsetof(State, carry));
                return;
            case 1:
                code.ADD(W0, W1, W2);
                code.LDR(W3, st, offsetof(State, carry));
                code.ADD(W0, W0, W3);
                return;
            case 2:
                code.SUBS(W0, W1, W2);
                // ARM64 C flag is inverted borrow (~CF): CC means borrow (x < y).
                code.CSET(W3, CC);
                code.STR(W3, st, offsetof(State, carry));
                return;
            case 3:
                code.SUB(W0, W1, W2);
                code.LDR(W3, st, offsetof(State, carry));
                code.SUB(W0, W0, W3);
                return;
            case 4:
                code.SXTW(X0, W1);
                code.SXTW(X2, W2);
                code.MUL(X0, X0, X2);
                code.LSR(X3, X0, 32);
                code.STR(W3, st, offsetof(State, carry));
                return;
            case 6:
                code.MOV(W1, W1);
                code.MOV(W2, W2);
                code.MUL(X0, X1, X2);
                code.LSR(X3, X0, 32);
                code.STR(W3, st, offsetof(State, carry));
                return;
            case 5:
                code.LDR(W0, st, offsetof(State, carry));
                return;
            case 7:
                code.MOV(W3, 0x1000);
                code.CMP(W1, W3);
                code.B(NE, fail_extended);
                code.MOV(W0, 0);
                return;
            case 8:
                code.CLZ(W0, W1);
                return;
            case 9:
                code.LSL(W0, W1, W2);
                return;
            case 10:
                code.LSR(W0, W1, W2);
                return;
            case 11:
                code.ASR(W0, W1, W2);
                return;
            case 12:
                code.AND(W0, W1, W2);
                return;
            case 13:
                code.AND(W0, W1, W2);
                code.MVN(W0, W0);
                return;
            case 14:
                code.ORR(W0, W1, W2);
                return;
            case 15:
                code.EOR(W0, W1, W2);
                return;
            case 16: {
                const Word dest = (imm >> 10) & 63, bit_count = (imm >> 5) & 31;
                const Word source = imm & 31;
                if (dest >= 32) {
                    code.B(fail_merge);
                    return;
                }
                code.MOV(W0, W1);
                if (bit_count == 0) {
                    return;
                }
                if (source > 0) {
                    code.LSR(W2, W2, static_cast<int>(source));
                }
                if (dest + bit_count <= 32) {
                    code.BFI(W0, W2, static_cast<int>(dest), static_cast<int>(bit_count));
                } else {
                    const Word bits_mask = (1U << bit_count) - 1;
                    const Word clear_mask = ~(bits_mask << dest);
                    code.MOV(W3, clear_mask);
                    code.AND(W0, W0, W3);
                    code.MOV(W3, bits_mask);
                    code.AND(W2, W2, W3);
                    code.LSL(W2, W2, static_cast<int>(dest));
                    code.ORR(W0, W0, W2);
                }
                return;
            }
            case 17: case 18: case 19: case 20: case 21:
                Compare(op);
                code.NEG(W0, W0);
                return;
            case 22:
                code.ADD(W3, W1, W2);
                code.AND(W1, W3, 0xffff);
                code.MOV(X0, st);
                code.LDR(X3, st, offsetof(State, read));
                code.BLR(X3);
                return;
            case 23: {
                if (imm < 2) {
                    code.B(fail_loop);
                    return;
                }
                oaknut::Label skip, done;
                code.LDR(W3, st, offsetof(State, loop_count));
                code.CBNZ(W3, fail_loop);
                code.CBZ(W1, skip);
                code.SUB(W1, W1, 1);
                code.STR(W1, st, offsetof(State, loop_count));
                code.MOV(W3, pc);
                code.STR(W3, st, offsetof(State, loop_start));
                code.MOV(W3, pc + imm - 1);
                code.STR(W3, st, offsetof(State, loop_end));
                code.B(done);
                code.l(skip);
                code.MOV(W3, pc + imm);
                code.STR(W3, st, offsetof(State, next_pc));
                code.l(done);
                code.MOV(W0, 0);
                return;
            }
            case 24:
                code.MOV(W3, pc + (imm & 0x7fff));
                code.STR(W3, st, offsetof(State, next_pc));
                code.MOV(W0, 0);
                return;
            case 25: case 26: case 27: case 28: case 29: {
                oaknut::Label not_taken;
                Compare(op);
                if ((imm & 0x8000) != 0) {
                    code.CBZ(W0, not_taken);
                } else {
                    code.CBNZ(W0, not_taken);
                }
                const auto offset = std::int32_t(imm << 19) >> 19;
                if (offset == -4096) {
                    code.MOV(W3, 1);
                    code.STRB(W3, st, offsetof(State, stopped));
                } else {
                    code.MOV(W3, Word(std::int32_t(pc) + offset));
                    code.STR(W3, st, offsetof(State, next_pc));
                    if ((imm & 0x4000) != 0) {
                        code.MOV(W3, 1);
                        code.STRB(W3, st, offsetof(State, cancel_end));
                    } else {
                        code.STRB(WZR, st, offsetof(State, cancel_end));
                    }
                }
                code.l(not_taken);
                code.MOV(W0, 0);
                return;
            }
            case 30:
                code.CMP(W1, 0xc00);
                code.B(CS, fail_dread);
                code.LDR(X3, st, offsetof(State, dram));
                code.MOV(W1, W1);
                code.LSL(X4, X1, 2);
                code.ADD(X3, X3, X4);
                code.LDR(W0, X3);
                return;
            case 31:
                code.CMP(W1, 0xc00);
                code.B(CS, fail_dwrite);
                code.LDR(X3, st, offsetof(State, dram));
                code.MOV(W1, W1);
                code.LSL(X4, X1, 2);
                code.ADD(X3, X3, X4);
                code.STR(W2, X3);
                code.MOV(W0, 0);
                return;
            default:
                code.MOV(W0, 0);
                return;
            }
        }

        std::unique_ptr<oaknut::CodeBlock> mem;
        std::vector<std::uint32_t> code_buf;
        oaknut::VectorCodeGenerator code;
        bool batch_emits{};
        std::vector<oaknut::Label> labels;
        std::vector<bool> loop_end, after_end;
        oaknut::Label table, dispatch, success, leave;
        oaknut::Label fail_underflow, fail_source, fail_destination, fail_extended, fail_merge,
            fail_loop, fail_dread, fail_dwrite, fail_output, fail_emit, fail_outside, fail_steps;
    };
#else
    struct Program {
        explicit Program(std::span<const Word>, bool) {}
        Word (*entry)(State*) = nullptr;
    };
#endif

    std::array<std::unique_ptr<Program>, 2> programs; ///< Plain, batching
    std::array<std::vector<Word>, 2> fallback_codes;  ///< Populated only if JIT compilation bailed
    std::array<std::uint64_t, 2> compiled_generations{~std::uint64_t{0}, ~std::uint64_t{0}};
    Program* program{}; ///< The one the last Prepare chose
    std::size_t active_slot{};
    bool compiled_batch{};
    std::unique_ptr<State> kept; ///< Options::keep_state
    std::unique_ptr<TuringMacroInterpreter> fallback_interpreter;
    bool kept_busy{};
};

} // namespace Tegra
