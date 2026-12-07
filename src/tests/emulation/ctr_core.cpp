// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <array>
#include <cstdint>
#include <cstring>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <catch2/catch_test_macros.hpp>

#include "emulation/ctr/emulator.h"
#include "emulation/ctr/loader.h"
#include "emulation/ctr/types.h"

namespace {

void AppendU16(std::vector<std::uint8_t>& buf, std::uint16_t v) {
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
}

void AppendU32(std::vector<std::uint8_t>& buf, std::uint32_t v) {
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

void WriteU32At(std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v) {
    buf[off + 0] = static_cast<std::uint8_t>(v & 0xFFu);
    buf[off + 1] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    buf[off + 2] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    buf[off + 3] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
}

void WriteU64At(std::vector<std::uint8_t>& buf, std::size_t off, std::uint64_t v) {
    WriteU32At(buf, off, static_cast<std::uint32_t>(v & 0xFFFF'FFFFu));
    WriteU32At(buf, off + 4, static_cast<std::uint32_t>(v >> 32));
}

struct RelocEntry {
    std::uint16_t skip = 0;
    std::uint16_t patch = 0;
};

std::vector<std::uint8_t> Build3dsx(std::span<const std::uint32_t> code_words,
                                    std::span<const std::uint8_t> rodata = {},
                                    std::span<const std::uint8_t> init_data = {},
                                    std::uint32_t bss_size = 0,
                                    std::span<const RelocEntry> code_abs = {},
                                    std::span<const RelocEntry> data_abs = {}) {
    std::vector<std::uint8_t> out;
    // 3DSX 32-byte header
    out.insert(out.end(), {'3', 'D', 'S', 'X'});
    AppendU16(out, 32); // header_size
    AppendU16(out, 8);  // reloc_header_size
    AppendU32(out, 0);  // version
    AppendU32(out, 0);  // flags
    AppendU32(out, static_cast<std::uint32_t>(code_words.size() * 4));
    AppendU32(out, static_cast<std::uint32_t>(rodata.size()));
    AppendU32(out, static_cast<std::uint32_t>(init_data.size() + bss_size));
    AppendU32(out, bss_size);

    // 3 relocation headers (code, rodata, data)
    AppendU32(out, static_cast<std::uint32_t>(code_abs.size()));
    AppendU32(out, 0);
    AppendU32(out, 0);
    AppendU32(out, 0);
    AppendU32(out, static_cast<std::uint32_t>(data_abs.size()));
    AppendU32(out, 0);

    // Segments
    for (const std::uint32_t w : code_words) {
        AppendU32(out, w);
    }
    out.insert(out.end(), rodata.begin(), rodata.end());
    out.insert(out.end(), init_data.begin(), init_data.end());

    // Relocation tables (code_abs, code_rel, ro_abs, ro_rel, data_abs, data_rel)
    for (const auto& r : code_abs) {
        AppendU16(out, r.skip);
        AppendU16(out, r.patch);
    }
    for (const auto& r : data_abs) {
        AppendU16(out, r.skip);
        AppendU16(out, r.patch);
    }
    return out;
}

std::vector<std::uint8_t> BuildUnencryptedNcch(std::span<const std::uint32_t> code_words,
                                               bool encrypted = false) {
    // Layout:
    // 0x000..0x1FF: NCCH header (512 bytes)
    // 0x200..0x9FF: ExHeader (0x800 bytes)
    // 0xA00..0xBFF: ExeFS header (0x200 bytes)
    // 0xC00..0xDFF: .code payload (512 bytes)
    std::vector<std::uint8_t> img(0xE00, 0);
    std::memcpy(img.data() + 0x100, "NCCH", 4);
    WriteU32At(img, 0x104, static_cast<std::uint32_t>(img.size() / 0x200));
    WriteU64At(img, 0x118, 0x00040000'00123400ULL);
    WriteU32At(img, 0x180, 0x400); // exheader_size
    img[0x18F] = encrypted ? 0x00u : 0x04u; // NoCrypto flag
    WriteU32At(img, 0x1A0, 5); // exefs_offset in 0x200 media units (0xA00)
    WriteU32At(img, 0x1A4, 2); // exefs_size in media units (0x400)

    // ExHeader at 0x200
    std::memcpy(img.data() + 0x200, "TESTCTR\0", 8);
    img[0x20D] = 0x00u; // uncompressed .code
    WriteU32At(img, 0x210, Emulation::Ctr::ProcessImageVAddr); // text addr
    WriteU32At(img, 0x214, 1);                                 // text pages
    WriteU32At(img, 0x218, static_cast<std::uint32_t>(code_words.size() * 4));
    WriteU32At(img, 0x21C, 0x4000);                            // stack size
    WriteU32At(img, 0x220, Emulation::Ctr::ProcessImageVAddr + 0x1000u); // ro addr
    WriteU32At(img, 0x224, 0);
    WriteU32At(img, 0x228, 0);
    WriteU32At(img, 0x230, Emulation::Ctr::ProcessImageVAddr + 0x2000u); // data addr
    WriteU32At(img, 0x234, 0);
    WriteU32At(img, 0x238, 0);
    WriteU32At(img, 0x23C, 0x1000); // bss size

    // ExeFS header at 0xA00
    std::memcpy(img.data() + 0xA00, ".code\0\0\0", 8);
    WriteU32At(img, 0xA08, 0); // offset relative to 0xC00
    WriteU32At(img, 0xA0C, static_cast<std::uint32_t>(code_words.size() * 4));

    for (std::size_t i = 0; i < code_words.size(); ++i) {
        WriteU32At(img, 0xC00 + i * 4, code_words[i]);
    }
    return img;
}

} // namespace

TEST_CASE("CTR 3DSX loader handles relocations, BSS, ARM11 execution, and W^X faults",
          "[ctr-core]") {
    using namespace Emulation::Ctr;

    // Code at 0x00100000:
    //   0x00: ldr r0, [pc, #16]   -> loads relocated pointer to data[0] (0x00102000)
    //   0x04: ldr r1, [r0]        -> reads initial data value 0x11223344
    //   0x08: add r1, r1, #1      -> 0x11223345
    //   0x0C: str r1, [r0, #4]    -> writes to BSS word at 0x00102004
    //   0x10: svc #0x03           -> ExitProcess
    //   0x14: b .
    //   0x18: literal word = 0x2000 (relocated -> 0x00102000)
    constexpr std::array<std::uint32_t, 7> code{
        0xE59F0010u, // ldr r0, [pc, #16] (pc=0x08 + 16 = 0x18)
        0xE5901000u, // ldr r1, [r0]
        0xE2811001u, // add r1, r1, #1
        0xE5801004u, // str r1, [r0, #4]
        0xEF000003u, // svc #0x03 (ExitProcess)
        0xEAFFFFFEu, // b .
        0x00002000u, // relative offset into data segment (aligned_code 0x1000 + aligned_ro 0x1000)
    };
    constexpr std::array<std::uint8_t, 4> rodata{0xDE, 0xAD, 0xBE, 0xEF};
    constexpr std::array<std::uint8_t, 4> init_data{0x44, 0x33, 0x22, 0x11};
    constexpr std::array<RelocEntry, 1> code_abs{{{6, 1}}};

    const auto image = Build3dsx(code, rodata, init_data, 0x100, code_abs);
    LoadError load_err{};
    auto emu = CtrEmulator::Create(image, load_err);
    INFO(load_err.detail);
    REQUIRE(emu);
    REQUIRE(load_err.Ok());
    REQUIRE(emu->ProgramInfo().format == ImageFormat::ThreeDsx);

    // Verify BSS was zero-initialized before execution
    REQUIRE(emu->ReadWord(0x00102004u) == 0u);
    REQUIRE(emu->ReadWord(0x00101000u) == 0xEFBEADDEu);

    RunOutcome outcome{};
    ExecutionError exec_err{};
    REQUIRE(emu->RunUntil(32, [](const CtrEmulator&) { return false; }, outcome, exec_err));
    REQUIRE(outcome.reason == StopReason::ProcessExited);
    REQUIRE(emu->HasProcessExited());
    REQUIRE(emu->Register(0) == 0x00102000u);
    REQUIRE(emu->Register(1) == 0x11223345u);
    REQUIRE(emu->ReadWord(0x00102004u) == 0x11223345u);

    // Verify W^X: writing to Rodata faults and latches
    constexpr std::array<std::uint32_t, 3> fault_code{
        0xE59F0000u, // ldr r0, [pc, #0] -> 0x00101000 (pc=0x00+8 = 0x08, index 2)
        0xE5801000u, // str r1, [r0]     -> PermissionDenied!
        0x00101000u,
    };
    const auto fault_img = Build3dsx(fault_code, rodata);
    auto fault_emu = CtrEmulator::Create(fault_img, load_err);
    REQUIRE(fault_emu);
    REQUIRE_FALSE(fault_emu->RunUntil(10, [](const CtrEmulator&) { return false; }, outcome, exec_err));
    REQUIRE(exec_err.kind == ExecutionErrorKind::MemoryFault);
    REQUIRE(exec_err.memory.kind == MemoryErrorKind::PermissionDenied);
    // Subsequent step must return latched fault
    ExecutionError second_err{};
    REQUIRE_FALSE(fault_emu->Step(second_err));
    REQUIRE(second_err.kind == ExecutionErrorKind::MemoryFault);
}

TEST_CASE("CTR ARM11 CP15 TLS, ControlMemory, OutputDebugString, and GetSystemTick SVCs work",
          "[ctr-core]") {
    using namespace Emulation::Ctr;

    // Guest program:
    //   0x00: mrc p15, 0, r6, c13, c0, 3   ; r6 = TPIDRURO (TLS vaddr)
    //   0x04: mov r0, #3                   ; op = MEMOP_COMMIT (3)
    //   0x08: mov r1, #0                   ; addr0 = 0 (auto-alloc)
    //   0x0C: mov r2, #0                   ; addr1 = 0
    //   0x10: mov r3, #0x1000              ; size = 4 KiB
    //   0x14: mov r4, #3                   ; perm = RW
    //   0x18: svc #0x01                    ; ControlMemory -> r0=res, r1=out_addr
    //   0x1C: mov r7, r1                   ; save allocated addr
    //   0x20: mov r5, #0x42
    //   0x24: str r5, [r7]                 ; write 0x42 into allocated heap
    //   0x28: ldr r0, [pc, #20]            ; r0 = rodata string ("HI!")
    //   0x2C: mov r1, #3                   ; length = 3
    //   0x30: svc #0x3D                    ; OutputDebugString
    //   0x34: svc #0x28                    ; GetSystemTick -> r0, r1
    //   0x38: mov r8, r0
    //   0x3C: svc #0x03                    ; ExitProcess
    //   0x40: b .
    //   0x44: literal 0x00101000
    constexpr std::array<std::uint32_t, 18> code{
        0xEE1D6F70u, // mrc p15, 0, r6, c13, c0, 3
        0xE3A00003u, // mov r0, #3
        0xE3A01000u, // mov r1, #0
        0xE3A02000u, // mov r2, #0
        0xE3A03A01u, // mov r3, #0x1000
        0xE3A04003u, // mov r4, #3
        0xEF000001u, // svc #0x01
        0xE1A07001u, // mov r7, r1
        0xE3A05042u, // mov r5, #0x42
        0xE5875000u, // str r5, [r7]
        0xE59F0014u, // ldr r0, [pc, #20] (pc=0x30 + 20 = 0x44)
        0xE3A01003u, // mov r1, #3
        0xEF00003Du, // svc #0x3D
        0xEF000028u, // svc #0x28
        0xE1A08000u, // mov r8, r0
        0xEF000003u, // svc #0x03
        0xEAFFFFFEu, // b .
        0x00101000u, // literal address of rodata
    };
    constexpr std::array<std::uint8_t, 4> rodata{'H', 'I', '!', '\0'};

    const auto image = Build3dsx(code, rodata);
    LoadError load_err{};
    auto emu = CtrEmulator::Create(image, load_err);
    REQUIRE(emu);

    RunOutcome outcome{};
    ExecutionError exec_err{};
    REQUIRE(emu->RunUntil(64, [](const CtrEmulator&) { return false; }, outcome, exec_err));
    REQUIRE(outcome.reason == StopReason::ProcessExited);
    REQUIRE(emu->Register(6) == TlsAreaVAddr);
    REQUIRE(emu->Register(7) == HeapVAddr);
    REQUIRE(emu->ReadWord(HeapVAddr) == 0x42u);
    REQUIRE(emu->Register(8) > 0u);
    REQUIRE(emu->DebugOutput().size() == 1);
    REQUIRE(emu->DebugOutput()[0] == "HI!");
}

TEST_CASE("CTR HLE IPC services (srv:, gsp::Gpu, hid:USER) and 90-deg framebuffer rendering work",
          "[ctr-core]") {
    using namespace Emulation::Ctr;

    // Simple idle guest loop so we can test both guest IPC and frame presentation.
    // Guest calls svcConnectToPort("srv:"), sends RegisterClient (0x00010002), then loops.
    //   0x00: ldr r1, [pc, #40]    ; "srv:" at rodata 0x00101000
    //   0x04: svc #0x2D            ; ConnectToPort -> r0=res, r1=srv_handle
    //   0x08: mov r6, r1           ; r6 = srv_handle
    //   0x0C: mrc p15, 0, r4, c13, c0, 3 ; r4 = TLS
    //   0x10: add r4, r4, #0x80    ; r4 = IPC command buffer
    //   0x14: ldr r5, [pc, #24]    ; 0x00010002 (srv:RegisterClient header)
    //   0x18: str r5, [r4]
    //   0x1C: mov r5, #0x20        ; CurrentProcess handle desc
    //   0x20: str r5, [r4, #4]
    //   0x24: mov r0, r6
    //   0x28: svc #0x32            ; SendSyncRequest
    //   0x2C: ldr r7, [r4, #4]     ; r7 = IPC result code (should be 0)
    //   0x30: b .
    //   0x34: literal 0x00101000 ("srv:")
    //   0x38: literal 0x00010002
    constexpr std::array<std::uint32_t, 15> code{
        0xE59F102Cu, // ldr r1, [pc, #44] (pc=0x08 + 44 = 0x34)
        0xEF00002Du, // svc #0x2D
        0xE1A06001u, // mov r6, r1
        0xEE1D4F70u, // mrc p15, 0, r4, c13, c0, 3
        0xE2844080u, // add r4, r4, #0x80
        0xE59F501Cu, // ldr r5, [pc, #28] (pc=0x1C + 28 = 0x38)
        0xE5845000u, // str r5, [r4]
        0xE3A05020u, // mov r5, #0x20
        0xE5845004u, // str r5, [r4, #4]
        0xE1A00006u, // mov r0, r6
        0xEF000032u, // svc #0x32
        0xE5947004u, // ldr r7, [r4, #4]
        0xEAFFFFFEu, // b .
        0x00101000u,
        0x00010002u,
    };
    constexpr std::array<std::uint8_t, 8> rodata{'s', 'r', 'v', ':', '\0', 0, 0, 0};

    const auto image = Build3dsx(code, rodata);
    LoadError load_err{};
    auto emu = CtrEmulator::Create(image, load_err);
    REQUIRE(emu);

    // Write a pure red RGB8 pixel (BGR = 0x00, 0x00, 0xFF) at Top Screen (0, 0).
    // On 3DS, pixel (x=0, y=0) is at column 0, row (240 - 1 - 0) = 239 in VRAM!
    const std::uint32_t top_fb_vaddr = VramVAddr;
    const std::uint32_t pixel00_offset = (TopScreenHeight - 1) * 3u;
    REQUIRE(emu->GetMemory().Write8(top_fb_vaddr + pixel00_offset + 0, 0x00u)); // B
    REQUIRE(emu->GetMemory().Write8(top_fb_vaddr + pixel00_offset + 1, 0x00u)); // G
    REQUIRE(emu->GetMemory().Write8(top_fb_vaddr + pixel00_offset + 2, 0xFFu)); // R

    // Also test GSP MemoryFill command filling Bottom screen VRAM with green RGB8 (0x00FF00 -> BGR 00,FF,00)
    std::array<std::uint32_t, 8> fill_cmd{
        static_cast<std::uint32_t>(GspCommandId::MemoryFill),
        VramPAddr + 0x0010'0000u,                         // start1
        0x0000'FF00u,                                     // value1 (B=00, G=FF, R=00)
        VramPAddr + 0x0010'0000u + 320u * 240u * 3u,      // end1
        0,
        0,
        0,
        (1u << 8) | 1u, // 24-bit width (mode 1) + enable
    };
    const std::uint8_t irq = emu->GetVideo().ProcessGspCommand(emu->GetMemory(), fill_cmd);
    REQUIRE(irq == static_cast<std::uint8_t>(GspInterruptId::PSC0));

    InputState input{};
    input.buttons = KeyA | KeyStart;
    ExecutionError exec_err{};
    REQUIRE(emu->RunFrame(input, exec_err));
    REQUIRE(emu->Register(6) != InvalidHandle);
    REQUIRE(emu->Register(7) == ResultSuccess.raw);

    // Top screen (0,0) should be pure red 0xFF0000FF (0xFFBBGGRR)
    REQUIRE(emu->TopScreen().size() == TopScreenWidth * TopScreenHeight);
    REQUIRE(emu->TopScreen()[0] == 0xFF00'00FFu);

    // Bottom screen (0,0) should be pure green 0xFF00FF00
    REQUIRE(emu->BottomScreen().size() == BottomScreenWidth * BottomScreenHeight);
    REQUIRE(emu->BottomScreen()[0] == 0xFF00'FF00u);

    // Combined video (400x480) has top at (0,0) and bottom centered at x=40, y=240
    REQUIRE(emu->CombinedVideo().size() == CombinedWidth * CombinedHeight);
    REQUIRE(emu->CombinedVideo()[0] == 0xFF00'00FFu);
    REQUIRE(emu->CombinedVideo()[240 * CombinedWidth + 40] == 0xFF00'FF00u);
}

TEST_CASE("CTR NCCH loader executes unencrypted images and rejects encrypted images",
          "[ctr-core]") {
    using namespace Emulation::Ctr;

    constexpr std::array<std::uint32_t, 3> code{
        0xE3A0007Bu, // mov r0, #123
        0xEF000003u, // svc #0x03 (ExitProcess)
        0xEAFFFFFEu, // b .
    };
    const auto plain_ncch = BuildUnencryptedNcch(code, false);
    REQUIRE(DetectImageFormat(plain_ncch) == ImageFormat::Ncch);

    LoadError err{};
    auto emu = CtrEmulator::Create(plain_ncch, err);
    INFO(err.detail);
    REQUIRE(emu);
    REQUIRE(emu->ProgramInfo().title == "TESTCTR");
    REQUIRE(emu->ProgramInfo().program_id == 0x00040000'00123400ULL);

    RunOutcome outcome{};
    ExecutionError exec_err{};
    REQUIRE(emu->RunUntil(16, [](const CtrEmulator&) { return false; }, outcome, exec_err));
    REQUIRE(outcome.reason == StopReason::ProcessExited);
    REQUIRE(emu->Register(0) == 123u);

    const auto enc_ncch = BuildUnencryptedNcch(code, true);
    LoadError enc_err{};
    auto rejected = CtrEmulator::Create(enc_ncch, enc_err);
    REQUIRE_FALSE(rejected);
    REQUIRE(enc_err.kind == LoadErrorKind::EncryptedImage);
}

TEST_CASE("CTR CoreTiming, PICA200 SubmitCmdList, and BLZ decompression work", "[ctr-core]") {
    using namespace Emulation::Ctr;

    // 1. CoreTiming ordering & cancellation
    CoreTiming timing;
    std::vector<std::uint64_t> fired;
    const auto ev_a = timing.RegisterEvent(
        "A", [&](std::uint64_t ud, std::int64_t) { fired.push_back(ud); });
    const auto ev_b = timing.RegisterEvent(
        "B", [&](std::uint64_t ud, std::int64_t) { fired.push_back(ud); });
    timing.ScheduleEvent(500, ev_a, 1);
    timing.ScheduleEvent(200, ev_b, 2);
    timing.ScheduleEvent(300, ev_a, 3);
    timing.UnscheduleEvent(ev_a, 3);
    timing.AddTicks(250);
    timing.Advance();
    REQUIRE(fired.size() == 1);
    REQUIRE(fired[0] == 2);
    timing.AddTicks(300);
    timing.Advance();
    REQUIRE(fired.size() == 2);
    REQUIRE(fired[1] == 1);

    // 2. PICA200 SubmitCmdList register write
    constexpr std::array<std::uint32_t, 1> idle{0xEAFFFFFEu};
    const auto image = Build3dsx(idle);
    LoadError load_err{};
    auto emu = CtrEmulator::Create(image, load_err);
    REQUIRE(emu);

    // Write a PICA command list into VRAM: reg 0x0040 = 0x12345678, mask=0xF, extra=0
    const std::uint32_t cmd_vaddr = VramVAddr + 0x0020'0000u;
    const std::uint32_t cmd_paddr = VramPAddr + 0x0020'0000u;
    REQUIRE(emu->GetMemory().Write32(cmd_vaddr + 0, 0x12345678u));
    REQUIRE(emu->GetMemory().Write32(cmd_vaddr + 4, (0xFu << 16) | 0x0040u));

    std::array<std::uint32_t, 8> submit_cmd{
        static_cast<std::uint32_t>(GspCommandId::SubmitCmdList),
        cmd_paddr,
        8u,
        0,
        0,
        0,
        0,
        0,
    };
    const std::uint8_t p3d_irq = emu->GetVideo().ProcessGspCommand(emu->GetMemory(), submit_cmd);
    REQUIRE(p3d_irq == static_cast<std::uint8_t>(GspInterruptId::P3D));
    REQUIRE(emu->GetVideo().ReadPicaReg(0x0040u) == 0x12345678u);

    // 3. BLZ decompression: 4 literal bytes "ABCD" (flag=0x00, 4 bytes reversed -> D, C, B, A)
    // Compressed stream: [D, C, B, A, 0x00] + 8-byte footer:
    //   top_and_bottom = (header_size=8 << 24) | (buffer_top_and_bottom_offset = 13)
    //   extra_size = 0 (Wait: 5 bytes + 8 header = 13 total, output size = 4 -> extra = -9? No:
    //   In BLZ, output_size = compressed.size() + extra_size! So compress 8 bytes "AAAAAAAA" with backreference!)
    //   "AAAAAAAA" (8 bytes):
    //     compressed bytes (written backwards from end):
    //       1 literal 'A' (bit 7 = 0), then 1 backref len=7 (encoded 7-3=4 -> 0x40), disp=1 (encoded 1-3 -> min disp is 3!).
    //     Use 6 bytes "ABCABC" -> 3 literals 'C','B','A' + 1 backref len=3 (0x00), disp=3 (encoded 0 -> 0x00, 0x00)!
    //     Wait: reverse-LZSS decodes from the END towards the BEGINNING:
    //       Start at out[5]: flag = 0x10 (bits 7..5 = 0,0,0 -> 3 literals; bit 4 = 1 -> backref len=3, disp=3):
    //       out[5] = 'C', out[4] = 'B', out[3] = 'A', then backref copies from out[3+3-1]=out[5] -> 'C','B','A' -> out[2]='C', out[1]='B', out[0]='A'!
    //     Bytes before footer: [0x00, 0x00, 'A', 'B', 'C', 0x10] (6 bytes) -> Wait: BLZ needs compressed.size() <= decompressed.size()!
    //     For 16 bytes "ABCABCABCABCABCA":
    //       3 literals ('A','C','B' at end) + backref len=13 (encoded 10 -> 0xA0), disp=3 (0x00) -> 6 bytes + 8 footer = 14 bytes -> extra_size = 2!
    const std::vector<std::uint8_t> blz{
        0x00, 0xA0, // backref: b0=0xA0 (len=13), b1=0x00 (disp=3) -> read backward: b0 is at higher addr!
        'B',  'C',  'A', // 3 literals (read backward: 'A', 'C', 'B')
        0x10,            // flag byte: 0,0,0 (3 literals), 1 (backref)
        14,   0,    0,   8, // buffer_top_and_bottom_offset = 14, header_size = 8
        2,    0,    0,   0, // extra_size = 2 (14 + 2 = 16 output bytes)
    };
    std::vector<std::uint8_t> decompressed;
    REQUIRE(DecompressBlz(blz, decompressed));
    REQUIRE(decompressed.size() == 16);
    const std::string_view expected = "ABCABCABCABCABCA";
    REQUIRE(std::memcmp(decompressed.data(), expected.data(), expected.size()) == 0);
}

TEST_CASE("CTR shared memory CloseHandle unmaps all mappings and owned memory is capped", "[ctr]") {
    using namespace Emulation::Ctr;

    MemorySystem memory;
    KernelSystem kernel;
    CoreTiming timing;

    const KernelHandle shmem = kernel.CreateSharedMemory(PageSize, "test:shmem");
    REQUIRE(shmem != InvalidHandle);

    std::array<std::uint32_t, 16> regs{};
    SvcCpuContext ctx{regs};

    // MapMemoryBlock twice at different vaddrs
    regs[0] = shmem;
    regs[1] = 0x1000'0000u;
    regs[2] = 0x3u;
    kernel.HandleSvc(0x1Fu, ctx, memory, timing);
    REQUIRE(regs[0] == ResultSuccess.raw);

    regs[0] = shmem;
    regs[1] = 0x1001'0000u;
    regs[2] = 0x3u;
    kernel.HandleSvc(0x1Fu, ctx, memory, timing);
    REQUIRE(regs[0] == ResultSuccess.raw);
    REQUIRE(memory.IsValidVirtualAddress(0x1000'0000u));
    REQUIRE(memory.IsValidVirtualAddress(0x1001'0000u));

    // CloseHandle via SVC 0x23 must unmap both ranges
    regs[0] = shmem;
    kernel.HandleSvc(0x23u, ctx, memory, timing);
    REQUIRE(regs[0] == ResultSuccess.raw);
    REQUIRE_FALSE(memory.IsValidVirtualAddress(0x1000'0000u));
    REQUIRE_FALSE(memory.IsValidVirtualAddress(0x1001'0000u));

    // Owned-memory size cap & reclamation on UnmapRange
    REQUIRE_FALSE(memory.MapOwnedMemory(HeapVAddr, FcramSize + PageSize, PagePermission::ReadWrite,
                                        MemoryState::Private));
    REQUIRE(memory.MapOwnedMemory(HeapVAddr, FcramSize, PagePermission::ReadWrite,
                                  MemoryState::Private));
    memory.UnmapRange(HeapVAddr, FcramSize);
    REQUIRE(memory.MapOwnedMemory(HeapVAddr, FcramSize, PagePermission::ReadWrite,
                                  MemoryState::Private));
}
