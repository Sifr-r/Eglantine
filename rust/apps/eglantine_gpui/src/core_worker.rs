// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use std::ffi::{CString, OsStr, OsString, c_char, c_int};
use std::io::Write;
use std::path::{Path, PathBuf};

pub const WORKER_FLAG: &str = "--core-worker";
pub const CORES_DIR_ENV: &str = "EGLANTINE_CORES_DIR";

type CoreEntryFn = unsafe extern "C" fn(argc: c_int, argv: *mut *mut c_char) -> c_int;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CoreWorker {
    Nx1,
    Nx2,
    Dolphin,
}

impl CoreWorker {
    pub fn parse(value: &str) -> Option<Self> {
        match value {
            "nx1" => Some(Self::Nx1),
            "nx2" => Some(Self::Nx2),
            "dolphin" => Some(Self::Dolphin),
            _ => None,
        }
    }

    pub const fn as_str(self) -> &'static str {
        match self {
            Self::Nx1 => "nx1",
            Self::Nx2 => "nx2",
            Self::Dolphin => "dolphin",
        }
    }

    pub const fn library_filename(self) -> &'static str {
        #[cfg(windows)]
        {
            match self {
                Self::Nx1 => "eglantine_nx1.dll",
                Self::Nx2 => "eglantine_nx2.dll",
                Self::Dolphin => "eglantine_dolphin.dll",
            }
        }
        #[cfg(target_os = "macos")]
        {
            match self {
                Self::Nx1 => "eglantine_nx1.dylib",
                Self::Nx2 => "eglantine_nx2.dylib",
                Self::Dolphin => "eglantine_dolphin.dylib",
            }
        }
        #[cfg(all(unix, not(target_os = "macos")))]
        {
            match self {
                Self::Nx1 => "eglantine_nx1.so",
                Self::Nx2 => "eglantine_nx2.so",
                Self::Dolphin => "eglantine_dolphin.so",
            }
        }
    }

    pub fn resolve_library_path(
        self,
        current_exe: &Path,
        cores_dir_override: Option<&Path>,
    ) -> PathBuf {
        if let Some(dir) = cores_dir_override
            && !dir.as_os_str().is_empty()
        {
            return dir.join(self.library_filename());
        }
        current_exe
            .parent()
            .filter(|parent| !parent.as_os_str().is_empty())
            .unwrap_or_else(|| Path::new("."))
            .join("cores")
            .join(self.library_filename())
    }
}

#[derive(Debug, PartialEq, Eq)]
pub enum WorkerDispatch {
    NotWorker,
    Run {
        core: CoreWorker,
        args: Vec<OsString>,
    },
    Invalid(String),
}

pub fn parse_worker_dispatch(args: impl IntoIterator<Item = OsString>) -> WorkerDispatch {
    let mut iter = args.into_iter();
    let _exe = iter.next();
    let Some(first) = iter.next() else {
        return WorkerDispatch::NotWorker;
    };
    let text = first.to_string_lossy();
    if text == WORKER_FLAG {
        let Some(core_arg) = iter.next() else {
            return WorkerDispatch::Invalid(
                "Missing core name after --core-worker (expected nx1, nx2, or dolphin)".into(),
            );
        };
        let core_text = core_arg.to_string_lossy();
        let Some(core) = CoreWorker::parse(core_text.as_ref()) else {
            return WorkerDispatch::Invalid(format!(
                "Unknown --core-worker '{core_text}' (expected nx1, nx2, or dolphin)"
            ));
        };
        return WorkerDispatch::Run {
            core,
            args: iter.collect(),
        };
    }
    if let Some(core_text) = text.strip_prefix("--core-worker=") {
        let Some(core) = CoreWorker::parse(core_text) else {
            return WorkerDispatch::Invalid(format!(
                "Unknown --core-worker '{core_text}' (expected nx1, nx2, or dolphin)"
            ));
        };
        return WorkerDispatch::Run {
            core,
            args: iter.collect(),
        };
    }
    WorkerDispatch::NotWorker
}

fn build_mutable_argv(
    exe_path: &Path,
    forwarded_args: &[OsString],
) -> Result<(Vec<Vec<u8>>, Vec<*mut c_char>), String> {
    let mut c_args = Vec::with_capacity(1 + forwarded_args.len());
    c_args.push(os_to_cstring(exe_path.as_os_str())?.into_bytes_with_nul());
    for arg in forwarded_args {
        c_args.push(os_to_cstring(arg.as_os_str())?.into_bytes_with_nul());
    }

    let mut argv: Vec<*mut c_char> = c_args
        .iter_mut()
        .map(|s| s.as_mut_ptr().cast::<c_char>())
        .collect();
    argv.push(std::ptr::null_mut());
    Ok((c_args, argv))
}

pub fn run_worker(
    core: CoreWorker,
    exe_path: &Path,
    forwarded_args: &[OsString],
) -> Result<i32, String> {
    let override_dir = std::env::var_os(CORES_DIR_ENV).map(PathBuf::from);
    let library_path = core.resolve_library_path(exe_path, override_dir.as_deref());
    if !library_path.is_file() {
        return Err(format!(
            "Core module for '{}' was not found at {}",
            core.as_str(),
            library_path.display()
        ));
    }

    let (_c_args, mut argv) = build_mutable_argv(exe_path, forwarded_args)?;
    let argc = c_int::try_from(argv.len().saturating_sub(1))
        .map_err(|_| "Too many command line arguments for core worker".to_string())?;

    let entry = load_core_entry(&library_path)?;
    // SAFETY: `entry` is a valid `eglantine_core_main` symbol from the loaded core shared library,
    // and `argv` is a valid NULL-terminated array of `argc` mutable NUL-terminated UTF-8 C buffers.
    let code = unsafe { entry(argc, argv.as_mut_ptr()) };
    Ok(code)
}

pub fn emit_gpui_load_error(forwarded_args: &[OsString], message: &str) {
    let Some(first) = forwarded_args.first().and_then(|arg| arg.to_str()) else {
        return;
    };
    let is_session = first == "--gpui-session";
    let is_tool = matches!(
        first,
        "--gpui-library" | "--gpui-content" | "--gpui-controller" | "--gpui-swkbd-test"
    );
    if !is_session && !is_tool {
        return;
    }

    let mut out = std::io::stdout().lock();
    let _ = writeln!(out, "{}", serde_json::json!({ "version": 1, "event": "ready" }));
    let _ = writeln!(
        out,
        "{}",
        serde_json::json!({ "version": 1, "event": "error", "message": message })
    );
    if is_session {
        let _ = writeln!(
            out,
            "{}",
            serde_json::json!({ "version": 1, "event": "state", "state": "stopping" })
        );
        let _ = writeln!(
            out,
            "{}",
            serde_json::json!({ "version": 1, "event": "state", "state": "stopped" })
        );
    }
    let _ = out.flush();
}

fn os_to_cstring(value: &OsStr) -> Result<CString, String> {
    let text = value.to_str().ok_or_else(|| {
        format!(
            "Argument contains invalid UTF-8 and cannot be passed to core worker: {}",
            value.to_string_lossy()
        )
    })?;
    CString::new(text).map_err(|_| "Argument contains an unexpected NUL byte".to_string())
}

fn canonicalize_library_path(library_path: &Path) -> Result<PathBuf, String> {
    let canonical = std::fs::canonicalize(library_path).map_err(|error| {
        format!(
            "Could not resolve absolute path for core module {}: {error}",
            library_path.display()
        )
    })?;
    #[cfg(windows)]
    let resolved = strip_verbatim_prefix_if_short(&canonical);
    #[cfg(not(windows))]
    let resolved = canonical;

    if !resolved.is_absolute() {
        return Err(format!(
            "Core module path {} did not resolve to an absolute path",
            library_path.display()
        ));
    }
    Ok(resolved)
}

#[cfg(windows)]
fn strip_verbatim_prefix_if_short(path: &Path) -> PathBuf {
    use std::os::windows::ffi::{OsStrExt, OsStringExt};

    const MAX_WIN32_PATH: usize = 260;
    const VERBATIM_PREFIX: [u16; 4] = [b'\\' as u16, b'\\' as u16, b'?' as u16, b'\\' as u16];
    const UNC_PREFIX: [u16; 4] = [b'U' as u16, b'N' as u16, b'C' as u16, b'\\' as u16];

    let units: Vec<u16> = path.as_os_str().encode_wide().collect();
    let Some(rest) = units.strip_prefix(&VERBATIM_PREFIX) else {
        return path.to_path_buf();
    };

    let candidate = if let Some(unc_rest) = rest.strip_prefix(&UNC_PREFIX) {
        let mut out = Vec::with_capacity(2 + unc_rest.len());
        out.push(b'\\' as u16);
        out.push(b'\\' as u16);
        out.extend_from_slice(unc_rest);
        Some(out)
    } else if rest.len() >= 3
        && u8::try_from(rest[0]).is_ok_and(|byte| byte.is_ascii_alphabetic())
        && rest[1] == b':' as u16
        && rest[2] == b'\\' as u16
    {
        Some(rest.to_vec())
    } else {
        None
    };

    if let Some(stripped) = candidate
        && stripped.len() < MAX_WIN32_PATH
    {
        let stripped_path = PathBuf::from(OsString::from_wide(&stripped));
        if stripped_path.is_absolute() {
            return stripped_path;
        }
    }

    path.to_path_buf()
}

#[cfg(windows)]
fn load_core_entry(library_path: &Path) -> Result<CoreEntryFn, String> {
    use std::os::windows::ffi::OsStrExt;

    type Hmodule = *mut std::ffi::c_void;
    type FarProc = *const std::ffi::c_void;

    const LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR: u32 = 0x0000_0100;
    const LOAD_LIBRARY_SEARCH_DEFAULT_DIRS: u32 = 0x0000_1000;

    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn LoadLibraryExW(
            lp_lib_file_name: *const u16,
            h_file: *mut std::ffi::c_void,
            dw_flags: u32,
        ) -> Hmodule;
        fn GetProcAddress(h_module: Hmodule, lp_proc_name: *const c_char) -> FarProc;
        fn FreeLibrary(h_lib_module: Hmodule) -> i32;
        fn GetLastError() -> u32;
    }

    let resolved_path = canonicalize_library_path(library_path)?;
    let wide: Vec<u16> = resolved_path
        .as_os_str()
        .encode_wide()
        .chain(std::iter::once(0))
        .collect();

    // SAFETY: `wide` is a NUL-terminated UTF-16 absolute canonical path; handle is intentionally
    // kept loaded for process life. Never fall back to LoadLibraryW's default search order.
    let handle = unsafe {
        LoadLibraryExW(
            wide.as_ptr(),
            std::ptr::null_mut(),
            LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS,
        )
    };
    if handle.is_null() {
        // SAFETY: `GetLastError` has no preconditions.
        let code = unsafe { GetLastError() };
        return Err(format!(
            "Could not load core module {} (Win32 error {code})",
            resolved_path.display()
        ));
    }

    // SAFETY: `handle` is non-null and symbol name is a static NUL-terminated ASCII string.
    let proc = unsafe { GetProcAddress(handle, c"eglantine_core_main".as_ptr()) };
    if proc.is_null() {
        // SAFETY: `GetLastError` has no preconditions.
        let code = unsafe { GetLastError() };
        // SAFETY: `handle` is a valid non-null HMODULE from `LoadLibraryExW` and we are aborting load.
        unsafe { FreeLibrary(handle) };
        return Err(format!(
            "Core module {} does not export eglantine_core_main (Win32 error {code})",
            resolved_path.display()
        ));
    }

    // SAFETY: `eglantine_core_main` matches `CoreEntryFn` (`extern "C" fn(c_int, *mut *mut c_char) -> c_int`).
    Ok(unsafe { std::mem::transmute::<FarProc, CoreEntryFn>(proc) })
}

#[cfg(unix)]
fn load_core_entry(library_path: &Path) -> Result<CoreEntryFn, String> {
    use std::ffi::CStr;
    use std::os::unix::ffi::OsStrExt;

    const RTLD_NOW: c_int = 2;
    #[cfg(target_os = "macos")]
    const RTLD_LOCAL: c_int = 4;
    #[cfg(not(target_os = "macos"))]
    const RTLD_LOCAL: c_int = 0;

    #[cfg_attr(target_os = "linux", link(name = "dl"))]
    unsafe extern "C" {
        fn dlopen(filename: *const c_char, flags: c_int) -> *mut std::ffi::c_void;
        fn dlsym(handle: *mut std::ffi::c_void, symbol: *const c_char) -> *mut std::ffi::c_void;
        fn dlclose(handle: *mut std::ffi::c_void) -> c_int;
        fn dlerror() -> *const c_char;
    }

    let resolved_path = canonicalize_library_path(library_path)?;
    let c_path = CString::new(resolved_path.as_os_str().as_bytes())
        .map_err(|_| "Core module path contains an unexpected NUL byte".to_string())?;

    // SAFETY: `c_path` is NUL-terminated; handle is intentionally kept loaded for process life.
    let handle = unsafe { dlopen(c_path.as_ptr(), RTLD_NOW | RTLD_LOCAL) };
    if handle.is_null() {
        // SAFETY: `dlerror` returns null or a valid NUL-terminated error string.
        let detail = unsafe {
            let err = dlerror();
            if err.is_null() {
                "unknown dlopen error".to_string()
            } else {
                CStr::from_ptr(err).to_string_lossy().into_owned()
            }
        };
        return Err(format!(
            "Could not load core module {}: {detail}",
            resolved_path.display()
        ));
    }

    // SAFETY: `handle` is non-null and symbol name is a static NUL-terminated ASCII string.
    let sym = unsafe { dlsym(handle, c"eglantine_core_main".as_ptr()) };
    if sym.is_null() {
        // SAFETY: `dlerror` returns null or a valid NUL-terminated error string.
        let detail = unsafe {
            let err = dlerror();
            if err.is_null() {
                "symbol not found".to_string()
            } else {
                CStr::from_ptr(err).to_string_lossy().into_owned()
            }
        };
        // SAFETY: `handle` is a valid non-null handle from `dlopen` and we are aborting load.
        unsafe { dlclose(handle) };
        return Err(format!(
            "Core module {} does not export eglantine_core_main: {detail}",
            resolved_path.display()
        ));
    }

    // SAFETY: `eglantine_core_main` matches `CoreEntryFn` (`extern "C" fn(c_int, *mut *mut c_char) -> c_int`).
    Ok(unsafe { std::mem::transmute::<*mut std::ffi::c_void, CoreEntryFn>(sym) })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parses_worker_dispatch_arguments() {
        assert_eq!(
            parse_worker_dispatch([OsString::from("eglantine")]),
            WorkerDispatch::NotWorker
        );
        assert_eq!(
            parse_worker_dispatch([OsString::from("eglantine"), OsString::from("--safe-theme")]),
            WorkerDispatch::NotWorker
        );
        assert_eq!(
            parse_worker_dispatch([
                OsString::from("eglantine"),
                OsString::from("--core-worker"),
                OsString::from("nx2"),
                OsString::from("--gpui-session"),
                OsString::from("-g"),
                OsString::from("game.nsp"),
            ]),
            WorkerDispatch::Run {
                core: CoreWorker::Nx2,
                args: vec![
                    OsString::from("--gpui-session"),
                    OsString::from("-g"),
                    OsString::from("game.nsp"),
                ],
            }
        );
        assert_eq!(
            parse_worker_dispatch([
                OsString::from("eglantine"),
                OsString::from("--core-worker=dolphin"),
                OsString::from("--gpui-session"),
            ]),
            WorkerDispatch::Run {
                core: CoreWorker::Dolphin,
                args: vec![OsString::from("--gpui-session")],
            }
        );
        assert!(matches!(
            parse_worker_dispatch([OsString::from("eglantine"), OsString::from("--core-worker")]),
            WorkerDispatch::Invalid(_)
        ));
        assert!(matches!(
            parse_worker_dispatch([
                OsString::from("eglantine"),
                OsString::from("--core-worker"),
                OsString::from("cemu"),
            ]),
            WorkerDispatch::Invalid(_)
        ));
        assert!(matches!(
            parse_worker_dispatch([
                OsString::from("eglantine"),
                OsString::from("--core-worker=bogus"),
            ]),
            WorkerDispatch::Invalid(_)
        ));
    }

    #[test]
    fn resolves_core_library_paths_and_platform_filenames() {
        let exe = Path::new("/opt/eglantine/bin/eglantine");
        assert_eq!(
            CoreWorker::Nx1.resolve_library_path(exe, None),
            PathBuf::from("/opt/eglantine/bin/cores").join(CoreWorker::Nx1.library_filename())
        );
        assert_eq!(
            CoreWorker::Nx2.resolve_library_path(exe, Some(Path::new("/tmp/custom-cores"))),
            PathBuf::from("/tmp/custom-cores").join(CoreWorker::Nx2.library_filename())
        );
        assert_eq!(
            CoreWorker::Dolphin.resolve_library_path(exe, Some(Path::new(""))),
            PathBuf::from("/opt/eglantine/bin/cores").join(CoreWorker::Dolphin.library_filename())
        );

        #[cfg(windows)]
        assert_eq!(CoreWorker::Nx1.library_filename(), "eglantine_nx1.dll");
        #[cfg(target_os = "macos")]
        assert_eq!(CoreWorker::Nx1.library_filename(), "eglantine_nx1.dylib");
        #[cfg(all(unix, not(target_os = "macos")))]
        assert_eq!(CoreWorker::Nx1.library_filename(), "eglantine_nx1.so");
    }

    #[test]
    fn canonicalizes_library_path_and_rejects_missing_or_invalid_modules() {
        let scratch = tempfile::tempdir().unwrap();
        let nested = scratch.path().join("sub").join("..");
        let fake_lib = scratch.path().join(CoreWorker::Nx2.library_filename());
        std::fs::write(&fake_lib, b"not-a-shared-library").unwrap();

        let unnormalized = nested.join(CoreWorker::Nx2.library_filename());
        let resolved = canonicalize_library_path(&unnormalized).unwrap();
        assert!(resolved.is_absolute());
        assert_eq!(
            resolved.file_name().and_then(|name| name.to_str()),
            Some(CoreWorker::Nx2.library_filename())
        );
        #[cfg(windows)]
        assert!(!resolved.to_string_lossy().starts_with(r"\\?\"));

        assert!(canonicalize_library_path(&scratch.path().join("missing.dll")).is_err());
        assert!(load_core_entry(&fake_lib).is_err());
        assert!(load_core_entry(Path::new("kernel32.dll")).is_err());
    }

    #[cfg(windows)]
    #[test]
    fn strips_windows_verbatim_prefix_only_when_short_and_absolute() {
        assert_eq!(
            strip_verbatim_prefix_if_short(Path::new(r"\\?\C:\Eglantine\cores\eglantine_nx2.dll")),
            PathBuf::from(r"C:\Eglantine\cores\eglantine_nx2.dll")
        );
        assert_eq!(
            strip_verbatim_prefix_if_short(Path::new(
                r"\\?\UNC\server\share\cores\eglantine_nx2.dll"
            )),
            PathBuf::from(r"\\server\share\cores\eglantine_nx2.dll")
        );
        assert_eq!(
            strip_verbatim_prefix_if_short(Path::new(r"C:\already\normal.dll")),
            PathBuf::from(r"C:\already\normal.dll")
        );

        let long_segment = "a".repeat(260);
        let long_verbatim = PathBuf::from(format!(r"\\?\C:\{long_segment}\eglantine_nx2.dll"));
        assert_eq!(strip_verbatim_prefix_if_short(&long_verbatim), long_verbatim);
    }

    #[test]
    fn build_mutable_argv_creates_nul_terminated_mutable_buffers() {
        let exe = Path::new("eglantine");
        let args = vec![OsString::from("--gpui-session"), OsString::from("demo.nsp")];
        let (buffers, argv) = build_mutable_argv(exe, &args).unwrap();
        assert_eq!(buffers.len(), 3);
        assert_eq!(argv.len(), 4);
        assert!(argv[3].is_null());
        assert_eq!(buffers[0], b"eglantine\0");
        assert_eq!(buffers[1], b"--gpui-session\0");
        assert_eq!(buffers[2], b"demo.nsp\0");
        // Verify each argv pointer points into its corresponding owned mutable buffer.
        for (buf, &ptr) in buffers.iter().zip(argv.iter()) {
            assert_eq!(ptr.cast_const().cast::<u8>(), buf.as_ptr());
        }
    }
}
