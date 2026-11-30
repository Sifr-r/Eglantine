// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use eglantine_library::ConsoleId;
use std::fs::{self, File};
use std::io::{self, Read, Seek, SeekFrom};
use std::path::Path;

const FORMATS: [&str; 13] = [
    "ISO", "GCM", "RVZ", "WIA", "WBFS", "GCZ", "CISO", "DOL", "WUD", "WUX", "RPX", "WUA", "WUHB",
];
const WII_MAGIC: &[u8; 4] = b"\x5d\x1c\x9e\xa3";
const GAMECUBE_MAGIC: &[u8; 4] = b"\xc2\x33\x9f\x3d";

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct ExternalGame {
    pub console: ConsoleId,
    pub format: &'static str,
    pub file_size: u64,
}

pub fn probe(path: &Path) -> Result<Option<ExternalGame>, String> {
    let Some(extension) = path.extension().and_then(|extension| extension.to_str()) else {
        return Ok(None);
    };
    let Some(format) = FORMATS.into_iter().find(|format| extension.eq_ignore_ascii_case(format)) else {
        return Ok(None);
    };
    let error = |cause| format!("Could not inspect {}: {cause}", path.display());
    if !fs::metadata(path).map_err(error)?.is_file() {
        return Ok(None);
    }
    let mut file = File::open(path).map_err(error)?;
    let file_size = file.metadata().map_err(error)?.len();
    let console = identify(format, &mut file, file_size).map_err(error)?;
    Ok(console.map(|console| ExternalGame { console, format, file_size }))
}

fn read_at<const N: usize>(
    reader: &mut (impl Read + Seek),
    len: u64,
    offset: u64,
) -> io::Result<Option<[u8; N]>> {
    if len.saturating_sub(offset) < N as u64 {
        return Ok(None);
    }
    let mut bytes = [0; N];
    reader.seek(SeekFrom::Start(offset))?;
    reader.read_exact(&mut bytes)?;
    Ok(Some(bytes))
}

fn disc_console(magic: &[u8]) -> Option<ConsoleId> {
    if magic.starts_with(WII_MAGIC) {
        Some(ConsoleId::Wii)
    } else if magic.get(4..8) == Some(GAMECUBE_MAGIC.as_slice()) {
        Some(ConsoleId::GameCube)
    } else {
        None
    }
}

fn identify(
    format: &str,
    reader: &mut (impl Read + Seek),
    len: u64,
) -> io::Result<Option<ConsoleId>> {
    match format {
        "ISO" | "GCM" => {
            return Ok(read_at::<8>(reader, len, 0x18)?.and_then(|bytes| disc_console(&bytes)));
        }
        "RVZ" | "WIA" => {
            // Dolphin's WIA/RVZ layout stores a type word at 0x48 and the raw disc header at 0x58.
            let expected_magic = if format == "RVZ" { b"RVZ\x01" } else { b"WIA\x01" };
            let Some(header) = read_at::<0x78>(reader, len, 0)? else {
                return Ok(None);
            };
            if !header.starts_with(expected_magic) {
                return Ok(None);
            }
            let declared_console = match &header[0x48..0x4c] {
                [0, 0, 0, 1] => ConsoleId::GameCube,
                [0, 0, 0, 2] => ConsoleId::Wii,
                _ => return Ok(None),
            };
            return Ok(disc_console(&header[0x70..]).filter(|&console| console == declared_console));
        }
        "WBFS" => {
            return Ok(read_at::<12>(reader, len, 0)?
                .filter(|header| header.starts_with(b"WBFS"))
                .map(|_| ConsoleId::Wii));
        }
        "GCZ" => {
            let Some(header) = read_at::<8>(reader, len, 0)? else {
                return Ok(None);
            };
            if header[0..4] != [0x01, 0xc0, 0x0b, 0xb1] {
                return Ok(None);
            }
            return Ok(match u32::from_le_bytes([header[4], header[5], header[6], header[7]]) {
                0 => Some(ConsoleId::GameCube),
                1 => Some(ConsoleId::Wii),
                _ => None,
            });
        }
        "CISO" => {
            if read_at::<4>(reader, len, 0)? != Some(*b"CISO") {
                return Ok(None);
            }
            return Ok(read_at::<8>(reader, len, 0x8018)?.and_then(|bytes| disc_console(&bytes)));
        }
        "DOL" => {
            let Some(header) = read_at::<0x100>(reader, len, 0)? else {
                return Ok(None);
            };
            let entry = u32::from_be_bytes([header[0xe0], header[0xe1], header[0xe2], header[0xe3]]);
            let valid_entry = (0x8000_0000..=0x817f_fffc).contains(&entry)
                || (0x0000_0000..=0x017f_fffc).contains(&entry);
            if !valid_entry {
                return Ok(None);
            }
            let has_text_section = (0..7).any(|i| {
                let off = u32::from_be_bytes([
                    header[i * 4],
                    header[i * 4 + 1],
                    header[i * 4 + 2],
                    header[i * 4 + 3],
                ]) as u64;
                let size = u32::from_be_bytes([
                    header[0x90 + i * 4],
                    header[0x90 + i * 4 + 1],
                    header[0x90 + i * 4 + 2],
                    header[0x90 + i * 4 + 3],
                ]) as u64;
                size > 0 && off >= 0x100 && off.saturating_add(size) <= len
            });
            return Ok(has_text_section.then_some(ConsoleId::GameCube));
        }
        _ => {}
    }

    let matches = match format {
        "WUD" => {
            read_at::<4>(reader, len, 0)? == Some(*b"WUP-")
                && read_at::<4>(reader, len, 0x10000)? == Some(*b"\xcc\x54\x9e\xb9")
        }
        "WUX" => read_at::<32>(reader, len, 0)?
            .is_some_and(|header| header.starts_with(b"WUX0\x2e\xd0\x99\x10")),
        "RPX" => read_at::<52>(reader, len, 0)?.is_some_and(|header| {
            header.starts_with(b"\x7fELF\x01\x02\x01\xca\xfe") && header[0x12..0x14] == [0, 20]
        }),
        "WUA" if len > 144 => {
            // The ZArchive version 1 footer ends in its big-endian size, version and magic.
            let mut expected = *b"\0\0\0\0\0\0\0\0\x61\xbf\x3a\x01\x16\x9f\x52\xd6";
            expected[..8].copy_from_slice(&len.to_be_bytes());
            read_at::<16>(reader, len, len - 16)? == Some(expected)
        }
        "WUHB" => read_at::<80>(reader, len, 0)?.is_some_and(|header| header.starts_with(b"WUHB")),
        _ => false,
    };
    Ok(matches.then_some(ConsoleId::WiiU))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::io::Cursor;

    fn identify_bytes(format: &str, bytes: &[u8]) -> Option<ConsoleId> {
        identify(format, &mut Cursor::new(bytes), bytes.len() as u64).unwrap()
    }

    #[test]
    fn checks_raw_disc_magic_for_gamecube_and_wii() {
        let mut disc = [0; 0x20];
        assert_eq!(identify_bytes("ISO", &disc), None);

        disc[0x1c..].copy_from_slice(&[0xc2, 0x33, 0x9f, 0x3d]);
        assert_eq!(identify_bytes("GCM", &disc), Some(ConsoleId::GameCube));
        assert_eq!(identify_bytes("ISO", &disc), Some(ConsoleId::GameCube));

        disc[0x18..0x1c].copy_from_slice(&[0x5d, 0x1c, 0x9e, 0xa3]);
        assert_eq!(identify_bytes("ISO", &disc), Some(ConsoleId::Wii));
        assert_eq!(identify_bytes("ISO", &disc[..0x1b]), None);
    }

    #[test]
    fn checks_compressed_container_type_and_embedded_disc_header() {
        let mut disc = [0; 0x78];
        disc[..4].copy_from_slice(b"RVZ\x01");
        disc[0x4b] = 2;
        disc[0x70..0x74].copy_from_slice(&[0x5d, 0x1c, 0x9e, 0xa3]);
        assert_eq!(identify_bytes("RVZ", &disc), Some(ConsoleId::Wii));
        assert_eq!(identify_bytes("WIA", &disc), None);

        disc[..4].copy_from_slice(b"WIA\x01");
        disc[0x4b] = 1;
        assert_eq!(identify_bytes("WIA", &disc), None);
        disc[0x70..].copy_from_slice(&[0, 0, 0, 0, 0xc2, 0x33, 0x9f, 0x3d]);
        assert_eq!(identify_bytes("WIA", &disc), Some(ConsoleId::GameCube));
    }

    #[test]
    fn checks_wii_u_disc_and_executable_signatures() {
        let mut wud = vec![0; 0x10004];
        wud[..4].copy_from_slice(b"WUP-");
        assert_eq!(identify_bytes("WUD", &wud), None);
        wud[0x10000..].copy_from_slice(&[0xcc, 0x54, 0x9e, 0xb9]);
        assert_eq!(identify_bytes("WUD", &wud), Some(ConsoleId::WiiU));

        let mut wux = [0; 32];
        wux[..8].copy_from_slice(b"WUX0\x2e\xd0\x99\x10");
        assert_eq!(identify_bytes("WUX", &wux), Some(ConsoleId::WiiU));
        assert_eq!(identify_bytes("WUX", &wux[..8]), None);

        let mut rpx = [0; 52];
        rpx[..9].copy_from_slice(b"\x7fELF\x01\x02\x01\xca\xfe");
        rpx[0x12..0x14].copy_from_slice(&20_u16.to_be_bytes());
        assert_eq!(identify_bytes("RPX", &rpx), Some(ConsoleId::WiiU));
        rpx[7] = 0;
        assert_eq!(identify_bytes("RPX", &rpx), None);
    }

    #[test]
    fn checks_wii_u_archive_footer_and_size() {
        let mut wua = [0; 160];
        wua[144..152].copy_from_slice(&160_u64.to_be_bytes());
        wua[152..].copy_from_slice(b"\x61\xbf\x3a\x01\x16\x9f\x52\xd6");
        assert_eq!(identify_bytes("WUA", &wua), Some(ConsoleId::WiiU));
        wua[151] = 159;
        assert_eq!(identify_bytes("WUA", &wua), None);
    }

    #[test]
    fn checks_wii_u_homebrew_bundle_magic_and_header_length() {
        let mut bundle = [0; 80];
        bundle[..4].copy_from_slice(b"WUHB");
        assert_eq!(identify_bytes("WUHB", &bundle), Some(ConsoleId::WiiU));
        assert_eq!(identify_bytes("WUHB", &bundle[..4]), None);
    }

    #[test]
    fn checks_wbfs_gcz_ciso_and_dol_signatures() {
        let mut wbfs = [0; 12];
        wbfs[..4].copy_from_slice(b"WBFS");
        assert_eq!(identify_bytes("WBFS", &wbfs), Some(ConsoleId::Wii));
        assert_eq!(identify_bytes("WBFS", &wbfs[..4]), None);

        let mut gcz = [0; 8];
        gcz[..4].copy_from_slice(&[0x01, 0xc0, 0x0b, 0xb1]);
        assert_eq!(identify_bytes("GCZ", &gcz), Some(ConsoleId::GameCube));
        gcz[4] = 1;
        assert_eq!(identify_bytes("GCZ", &gcz), Some(ConsoleId::Wii));
        gcz[4] = 2;
        assert_eq!(identify_bytes("GCZ", &gcz), None);

        let mut ciso = vec![0; 0x8020];
        ciso[..4].copy_from_slice(b"CISO");
        ciso[0x801c..0x8020].copy_from_slice(&[0xc2, 0x33, 0x9f, 0x3d]);
        assert_eq!(identify_bytes("CISO", &ciso), Some(ConsoleId::GameCube));
        ciso[0x8018..0x801c].copy_from_slice(&[0x5d, 0x1c, 0x9e, 0xa3]);
        assert_eq!(identify_bytes("CISO", &ciso), Some(ConsoleId::Wii));

        let mut dol = vec![0; 0x104];
        dol[0x00..0x04].copy_from_slice(&0x100_u32.to_be_bytes());
        dol[0x90..0x94].copy_from_slice(&4_u32.to_be_bytes());
        dol[0xe0..0xe4].copy_from_slice(&0x8000_3100_u32.to_be_bytes());
        assert_eq!(identify_bytes("DOL", &dol), Some(ConsoleId::GameCube));
        dol[0xe0..0xe4].copy_from_slice(&0xDEAD_BEEF_u32.to_be_bytes());
        assert_eq!(identify_bytes("DOL", &dol), None);
    }
}
