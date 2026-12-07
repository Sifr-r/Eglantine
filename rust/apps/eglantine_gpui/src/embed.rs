// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use eglantine_gpui::session::ViewportRect;

pub const GAME_TOP_BAR_HEIGHT: f32 = 48.0;

#[cfg(windows)]
mod platform {
    use super::ViewportRect;

    const GWL_STYLE: i32 = -16;
    const WS_CLIPCHILDREN: isize = 0x0200_0000;
    const SWP_NOSIZE: u32 = 0x0001;
    const SWP_NOMOVE: u32 = 0x0002;
    const SWP_NOZORDER: u32 = 0x0004;
    const SWP_FRAMECHANGED: u32 = 0x0020;

    #[repr(C)]
    struct Rect {
        left: i32,
        top: i32,
        right: i32,
        bottom: i32,
    }

    struct SearchState {
        visible_match: isize,
        fallback_match: isize,
    }

    #[link(name = "kernel32")]
    unsafe extern "system" {
        fn GetCurrentThreadId() -> u32;
    }

    #[link(name = "user32")]
    unsafe extern "system" {
        fn EnumThreadWindows(
            thread_id: u32,
            enum_fn: unsafe extern "system" fn(isize, isize) -> i32,
            lparam: isize,
        ) -> i32;
        fn GetParent(hwnd: isize) -> isize;
        fn IsWindowVisible(hwnd: isize) -> i32;
        fn IsWindow(hwnd: isize) -> i32;
        fn GetWindowTextW(hwnd: isize, text: *mut u16, max_count: i32) -> i32;
        fn GetClientRect(hwnd: isize, rect: *mut Rect) -> i32;
        fn GetWindowLongPtrW(hwnd: isize, index: i32) -> isize;
        fn SetWindowLongPtrW(hwnd: isize, index: i32, new_long: isize) -> isize;
        fn SetWindowPos(
            hwnd: isize,
            hwnd_insert_after: isize,
            x: i32,
            y: i32,
            cx: i32,
            cy: i32,
            flags: u32,
        ) -> i32;
    }

    unsafe extern "system" fn enum_thread_window(hwnd: isize, lparam: isize) -> i32 {
        // SAFETY: `lparam` is `&mut SearchState` passed by `current_window_hwnd` for the duration of `EnumThreadWindows`.
        let state = unsafe { &mut *(lparam as *mut SearchState) };
        // SAFETY: `hwnd` is a valid window handle supplied by `EnumThreadWindows`.
        if unsafe { GetParent(hwnd) } != 0 {
            return 1;
        }
        let mut title = [0u16; 64];
        // SAFETY: `hwnd` is a valid window handle and `title` is a writable 64-element UTF-16 buffer.
        let len = unsafe { GetWindowTextW(hwnd, title.as_mut_ptr(), title.len() as i32) };
        let Some(text) = super::decode_window_title(&title, len) else {
            return 1;
        };
        if text == "Eglantine" || text.starts_with("Eglantine") {
            // SAFETY: `hwnd` is a valid window handle supplied by `EnumThreadWindows`.
            if unsafe { IsWindowVisible(hwnd) } != 0 {
                state.visible_match = hwnd;
                return 0;
            }
            if state.fallback_match == 0 {
                state.fallback_match = hwnd;
            }
        }
        1
    }

    pub fn current_window_hwnd() -> Option<u64> {
        let mut state = SearchState { visible_match: 0, fallback_match: 0 };
        // SAFETY: `GetCurrentThreadId` has no preconditions.
        let thread_id = unsafe { GetCurrentThreadId() };
        // SAFETY: `enum_thread_window` matches the Win32 `WNDENUMPROC` signature and `state` outlives the synchronous call.
        unsafe {
            EnumThreadWindows(thread_id, enum_thread_window, &mut state as *mut SearchState as isize);
        }
        let hwnd = if state.visible_match != 0 { state.visible_match } else { state.fallback_match };
        // SAFETY: `IsWindow` safely validates any HWND value when `hwnd != 0`.
        if hwnd == 0 || unsafe { IsWindow(hwnd) } == 0 {
            return None;
        }
        // SAFETY: `hwnd` was just validated by `IsWindow`.
        let style = unsafe { GetWindowLongPtrW(hwnd, GWL_STYLE) };
        if style != 0 && (style & WS_CLIPCHILDREN) == 0 {
            // SAFETY: `hwnd` is a valid window handle; `GWL_STYLE` accepts `style | WS_CLIPCHILDREN`,
            // and `SetWindowPos` with `SWP_FRAMECHANGED` flushes the updated style.
            unsafe {
                SetWindowLongPtrW(hwnd, GWL_STYLE, style | WS_CLIPCHILDREN);
                SetWindowPos(
                    hwnd,
                    0,
                    0,
                    0,
                    0,
                    0,
                    SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED,
                );
            }
        }
        Some(hwnd as u64)
    }

    pub fn viewport_rect(hwnd: u64, top_inset_logical: f32, scale_factor: f32) -> Option<ViewportRect> {
        let raw = hwnd as isize;
        // SAFETY: `IsWindow` safely validates `raw` when `hwnd != 0`.
        if hwnd == 0 || unsafe { IsWindow(raw) } == 0 {
            return None;
        }
        let mut rect = Rect { left: 0, top: 0, right: 0, bottom: 0 };
        // SAFETY: `raw` is a valid window handle and `rect` is a writable `RECT`.
        if unsafe { GetClientRect(raw, &mut rect) } == 0 {
            return None;
        }
        let top = (top_inset_logical * scale_factor).round().max(0.0) as i32;
        let width = (rect.right - rect.left).max(1);
        let height = ((rect.bottom - rect.top) - top).max(1);
        Some(ViewportRect { x: 0, y: top, width, height })
    }
}

#[cfg(not(windows))]
mod platform {
    use super::ViewportRect;

    pub fn current_window_hwnd() -> Option<u64> {
        None
    }

    pub fn viewport_rect(_hwnd: u64, _top_inset_logical: f32, _scale_factor: f32) -> Option<ViewportRect> {
        None
    }
}

pub use platform::{current_window_hwnd, viewport_rect};

#[cfg_attr(not(windows), allow(dead_code))]
fn decode_window_title(buf: &[u16], len: i32) -> Option<String> {
    if len <= 0 {
        return None;
    }
    let clamped = (len as usize).min(buf.len());
    let slice = &buf[..clamped];
    let end = slice.iter().position(|&c| c == 0).unwrap_or(slice.len());
    Some(String::from_utf16_lossy(&slice[..end]))
}

#[cfg(test)]
mod tests {
    use super::decode_window_title;

    #[test]
    fn decode_window_title_clamps_length_and_splits_at_first_nul() {
        assert_eq!(decode_window_title(&[0; 8], 0), None);
        assert_eq!(decode_window_title(&[0; 8], -1), None);

        let mut buf = [0u16; 16];
        for (dst, src) in buf.iter_mut().zip("Eglantine\0extra".encode_utf16()) {
            *dst = src;
        }
        assert_eq!(decode_window_title(&buf, 999).as_deref(), Some("Eglantine"));
    }
}
