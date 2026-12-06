// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shader_recompiler/frontend/ampere/translate/translator.h"

namespace Shader::Ampere::Translate {

TranslateOutcome AmpereTranslator::TranslateTex(const Instruction&, u32, const GuardState&) {
    return Fail("TEX not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateTld(const Instruction&, u32, const GuardState&) {
    return Fail("TLD not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateTld4(const Instruction&, u32, const GuardState&) {
    return Fail("TLD4 not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateTxq(const Instruction&, u32, const GuardState&) {
    return Fail("TXQ not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateTxd(const Instruction&, u32, const GuardState&) {
    return Fail("TXD not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateTmml(const Instruction&, u32, const GuardState&) {
    return Fail("TMML not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateSuld(const Instruction&, u32, const GuardState&) {
    return Fail("SULD not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateSust(const Instruction&, u32, const GuardState&) {
    return Fail("SUST not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateSuatom(const Instruction&, u32, const GuardState&) {
    return Fail("SUATOM not yet implemented in native IR");
}

TranslateOutcome AmpereTranslator::TranslateSured(const Instruction&, u32, const GuardState&) {
    return Fail("SURED not yet implemented in native IR");
}

} // namespace Shader::Ampere::Translate
