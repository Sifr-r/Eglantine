// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

fn main() {
    let target_os = std::env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    let target_env = std::env::var("CARGO_CFG_TARGET_ENV").unwrap_or_default();
    if target_os == "windows" && target_env == "msvc" {
        println!("cargo:rustc-link-arg-bin=eglantine-gpui=/EXPORT:NvOptimusEnablement,DATA");
        println!(
            "cargo:rustc-link-arg-bin=eglantine-gpui=/EXPORT:AmdPowerXpressRequestHighPerformance,DATA"
        );
    }
}
