// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <map>
#include <mutex>
#include <tuple>

#include "shader_recompiler/frontend/ampere/native_translate.h"
#include "shader_recompiler/frontend/ampere/translate/control_flow.h"
#include "shader_recompiler/frontend/maxwell/translate_program.h"

namespace Shader::Ampere {
namespace {
std::atomic<s8> g_native_ir_override{-1};
std::atomic<u64> g_native_ir_success_count{0};
std::atomic<u64> g_native_ir_fallback_count{0};
std::mutex g_fallback_histogram_mutex;
std::map<std::tuple<Stage, u32, std::string>, u64> g_fallback_histogram;
} // namespace

bool IsNativeAmpereIrEnabled() noexcept {
    const s8 ov = g_native_ir_override.load(std::memory_order_relaxed);
    if (ov >= 0) {
        return ov != 0;
    }
    static const bool env_default = [] {
        const char* const value = std::getenv("EDEN_NX2_NATIVE_IR");
        return value == nullptr || value[0] != '0';
    }();
    return env_default;
}

void SetNativeAmpereIrEnabledOverride(std::optional<bool> enabled) noexcept {
    if (!enabled.has_value()) {
        g_native_ir_override.store(-1, std::memory_order_relaxed);
    } else {
        g_native_ir_override.store(*enabled ? 1 : 0, std::memory_order_relaxed);
    }
}

void ResetNativeIrStats() noexcept {
    g_native_ir_success_count.store(0, std::memory_order_relaxed);
    g_native_ir_fallback_count.store(0, std::memory_order_relaxed);
    std::scoped_lock lock{g_fallback_histogram_mutex};
    g_fallback_histogram.clear();
}

u64 NativeIrSuccessCount() noexcept {
    return g_native_ir_success_count.load(std::memory_order_relaxed);
}

u64 NativeIrFallbackCount() noexcept {
    return g_native_ir_fallback_count.load(std::memory_order_relaxed);
}

std::vector<NativeIrFallbackEntry> NativeIrFallbackHistogram() {
    std::vector<NativeIrFallbackEntry> entries;
    {
        std::scoped_lock lock{g_fallback_histogram_mutex};
        entries.reserve(g_fallback_histogram.size());
        for (const auto& [key, count] : g_fallback_histogram) {
            const auto& [stage, opcode, reason] = key;
            entries.push_back(NativeIrFallbackEntry{
                .stage = stage,
                .opcode = opcode,
                .reason = reason,
                .count = count,
            });
        }
    }
    std::sort(entries.begin(), entries.end(), [](const auto& a, const auto& b) {
        return std::tie(b.count, a.stage, a.opcode, a.reason) <
               std::tie(a.count, b.stage, b.opcode, b.reason);
    });
    return entries;
}

NativeTranslateResult TryTranslateProgram(ObjectPool<IR::Inst>& inst_pool,
                                          ObjectPool<IR::Block>& block_pool, Environment& env,
                                          std::span<const Instruction> code,
                                          const HostTranslateInfo& host_info) {
    NativeTranslateResult result;
    auto cf = Translate::BuildNativeSyntaxList(inst_pool, block_pool, env, env.ShaderStage(), code);
    if (!cf.ok) {
        g_native_ir_fallback_count.fetch_add(1, std::memory_order_relaxed);
        {
            std::scoped_lock lock{g_fallback_histogram_mutex};
            ++g_fallback_histogram[{env.ShaderStage(), cf.fallback_opcode, cf.fallback_reason}];
        }
        result.fallback_reason = std::move(cf.fallback_reason);
        result.fallback_offset = cf.fallback_offset;
        result.fallback_opcode = cf.fallback_opcode;
        return result;
    }

    IR::Program program;
    program.syntax_list = std::move(cf.syntax_list);
    Maxwell::OptimizeAndFinalizeProgram(env, program, host_info);
    g_native_ir_success_count.fetch_add(1, std::memory_order_relaxed);
    result.program = std::move(program);
    return result;
}

} // namespace Shader::Ampere
