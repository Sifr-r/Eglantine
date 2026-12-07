// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

use crate::library::replace;
use eglantine_library::ConsoleId;
use std::hash::{DefaultHasher, Hash, Hasher};
use std::io;
use std::path::{Path, PathBuf};
use std::process::Command;

const MAX_COVER_BYTES: usize = 16 * 1024 * 1024;
const MAX_HTML_BYTES: usize = 4 * 1024 * 1024;
const MAX_TITLE_TXT_BYTES: usize = 4096;
const MIN_CANDIDATE_SCORE: i32 = 300;
const MAX_ICON_DOWNLOADS: usize = 3;
const LIBRETRO_FORBIDDEN: [char; 11] = ['&', '*', '/', ':', '`', '<', '>', '?', '\\', '|', '"'];

pub(crate) struct ImageCacheLimits<'a> {
    pub prefix: &'a str,
    pub max_dim: u32,
    pub max_alloc: u64,
    pub format_err: &'a str,
}

pub(crate) fn cache_validated_image(
    cache_dir: &Path,
    game_path: &Path,
    bytes: &[u8],
    limits_spec: ImageCacheLimits<'_>,
    decode_err: impl FnOnce(&image::ImageError) -> String,
) -> Result<PathBuf, String> {
    let ext = match image::guess_format(bytes) {
        Ok(image::ImageFormat::Png) => "png",
        Ok(image::ImageFormat::Jpeg) => "jpg",
        Ok(image::ImageFormat::WebP) => "webp",
        _ => return Err(limits_spec.format_err.to_owned()),
    };
    let mut reader = image::ImageReader::new(io::Cursor::new(bytes));
    let format = image::ImageFormat::from_extension(ext)
        .ok_or_else(|| limits_spec.format_err.to_owned())?;
    reader.set_format(format);
    let mut limits = image::Limits::default();
    limits.max_image_width = Some(limits_spec.max_dim);
    limits.max_image_height = Some(limits_spec.max_dim);
    limits.max_alloc = Some(limits_spec.max_alloc);
    reader.limits(limits);
    reader.decode().map_err(|error| decode_err(&error))?;

    let mut hash = DefaultHasher::new();
    game_path.hash(&mut hash);
    bytes.hash(&mut hash);
    let path = cache_dir.join(format!("{}{:016x}.{ext}", limits_spec.prefix, hash.finish()));
    if !path.is_file() {
        replace(&path, bytes)?;
    }
    Ok(path)
}

pub fn validate_and_cache_cover(
    cache_dir: &Path,
    game_path: &Path,
    bytes: &[u8],
) -> Result<PathBuf, String> {
    if bytes.is_empty() {
        return Err("Cover image file is empty.".into());
    }
    if bytes.len() > MAX_COVER_BYTES {
        return Err("Cover image exceeds the 16 MiB size limit.".into());
    }
    cache_validated_image(
        cache_dir,
        game_path,
        bytes,
        ImageCacheLimits {
            prefix: "custom-",
            max_dim: 4096,
            max_alloc: 96 * 1024 * 1024,
            format_err: "Unsupported cover image format (expected PNG, JPG, or WebP).",
        },
        |error| format!("Could not decode cover image: {error}"),
    )
}

pub fn sanitize_libretro_name(title: &str) -> String {
    title
        .trim()
        .chars()
        .map(|ch| if LIBRETRO_FORBIDDEN.contains(&ch) { '_' } else { ch })
        .collect()
}

pub fn strip_title_tags(title: &str) -> String {
    let mut out = String::with_capacity(title.len());
    let mut paren_depth = 0usize;
    let mut bracket_depth = 0usize;
    let mut prev_space = true;

    for ch in title.trim().chars() {
        match ch {
            '(' => paren_depth += 1,
            ')' if paren_depth > 0 => paren_depth -= 1,
            '[' => bracket_depth += 1,
            ']' if bracket_depth > 0 => bracket_depth -= 1,
            _ if paren_depth == 0 && bracket_depth == 0 => {
                if ch.is_whitespace() {
                    if !prev_space {
                        out.push(' ');
                        prev_space = true;
                    }
                } else {
                    out.push(ch);
                    prev_space = false;
                }
            }
            _ => {}
        }
    }

    out.trim().to_owned()
}

pub fn normalize_game_slug(title: &str) -> String {
    let lowered = title
        .to_lowercase()
        .replace(['é', 'è', 'ê'], "e")
        .replace('ō', "o")
        .replace('ä', "a")
        .replace('ö', "o")
        .replace('ü', "u")
        .replace('ñ', "n");

    let mut out = String::with_capacity(lowered.len());
    let mut prev_dash = true;
    for ch in lowered.chars() {
        if ch.is_ascii_alphanumeric() {
            out.push(ch);
            prev_dash = false;
        } else if (ch == ' ' || ch == '_' || ch == '-') && !prev_dash {
            out.push('-');
            prev_dash = true;
        }
    }
    while out.ends_with('-') {
        out.pop();
    }
    out
}

pub fn resolve_game_name_alias(raw_name: &str, program_id: Option<&str>) -> String {
    let slug = normalize_game_slug(raw_name);
    let alias = match slug.as_str() {
        "mkw" | "mariokartworld" | "mario-kart-world" => Some("Mario Kart World"),
        "dkb" | "donkeykongbananza" => Some("Donkey Kong Bananza"),
        "kar" | "kirbyairriders" => Some("Kirby Air Riders"),
        "mp4" | "metroidprime4" => Some("Metroid Prime 4: Beyond"),
        "plza" | "pokemonlegendsza" => Some("Pokemon Legends: Z-A"),
        "mk8" | "mk8d" => Some("Mario Kart 8 Deluxe"),
        "smo" => Some("Super Mario Odyssey"),
        "botw" => Some("The Legend of Zelda: Breath of the Wild"),
        "totk" => Some("The Legend of Zelda: Tears of the Kingdom"),
        "ssbu" => Some("Super Smash Bros. Ultimate"),
        "acnh" => Some("Animal Crossing: New Horizons"),
        "smbw" => Some("Super Mario Bros. Wonder"),
        "splatoon3" => Some("Splatoon 3"),
        "xc3" => Some("Xenoblade Chronicles 3"),
        "lm3" => Some("Luigi's Mansion 3"),
        "pikmin4" => Some("Pikmin 4"),
        _ => None,
    };
    if let Some(resolved) = alias {
        return resolved.to_owned();
    }

    if let Some(id) = valid_program_id(program_id)
        && (slug.is_empty() || looks_like_hex_id(raw_name))
    {
        let known = match id.as_str() {
            "0400C3F00006E000" => Some("Mario Kart World"),
            "0100000000010000" => Some("Super Mario Odyssey"),
            "0100152000022000" => Some("Mario Kart 8 Deluxe"),
            "01007EF00011E000" => Some("The Legend of Zelda: Breath of the Wild"),
            "0100F2C0115B6000" => Some("The Legend of Zelda: Tears of the Kingdom"),
            "01006A800016E000" => Some("Super Smash Bros. Ultimate"),
            "01006F8002326000" => Some("Animal Crossing: New Horizons"),
            _ => None,
        };
        if let Some(resolved) = known {
            return resolved.to_owned();
        }
    }

    raw_name.replace('_', " ").trim().to_owned()
}

pub fn decode_html_entities(text: &str) -> String {
    text.replace("&amp;", "&")
        .replace("&lt;", "<")
        .replace("&gt;", ">")
        .replace("&quot;", "\"")
        .replace("&#039;", "'")
        .replace("&#39;", "'")
        .replace("&apos;", "'")
        .replace("&eacute;", "\u{00e9}")
}

pub fn parse_switchicon_results(html: &str) -> Vec<(u32, String)> {
    const ID_MARKER: &str = "detail.php?id=";
    const TITLE_MARKER: &str = "<td><center>";

    let mut out = Vec::new();
    let mut pos = 0usize;
    while out.len() < 16 {
        let Some(id_rel) = html[pos..].find(ID_MARKER) else {
            break;
        };
        pos += id_rel + ID_MARKER.len();
        let digits: String = html[pos..]
            .chars()
            .take_while(char::is_ascii_digit)
            .collect();
        if digits.is_empty() || digits.len() > 9 {
            continue;
        }
        let Ok(id) = digits.parse::<u32>() else {
            continue;
        };
        let Some(title_rel) = html[pos..].find(TITLE_MARKER) else {
            break;
        };
        let title_begin = pos + title_rel + TITLE_MARKER.len();
        let Some(title_end_rel) = html[title_begin..].find("</center>") else {
            break;
        };
        let raw_title = &html[title_begin..title_begin + title_end_rel];
        let title = decode_html_entities(raw_title).trim().to_owned();
        if !title.is_empty() && !title.contains('<') {
            out.push((id, title));
        }
        pos = title_begin + title_end_rel;
    }
    out
}

pub fn score_candidate_title(candidate: &str, query: &str) -> i32 {
    let c_slug = normalize_game_slug(candidate);
    let q_slug = normalize_game_slug(query);
    if c_slug.is_empty() || q_slug.is_empty() {
        return -1000;
    }
    if c_slug == q_slug {
        return 1000;
    }

    let mut score = 0i32;
    let q_prefix = format!("{q_slug}-");
    let c_prefix = format!("{c_slug}-");
    if c_slug.starts_with(&q_prefix) || q_slug.starts_with(&c_prefix) {
        score += 750 - c_slug.len().abs_diff(q_slug.len()) as i32;
    } else if c_slug.contains(&q_slug) {
        score += 600;
    }

    let q_words: std::collections::BTreeSet<&str> =
        q_slug.split('-').filter(|word| !word.is_empty()).collect();
    let c_words: std::collections::BTreeSet<&str> =
        c_slug.split('-').filter(|word| !word.is_empty()).collect();
    let overlap = q_words.iter().filter(|word| c_words.contains(*word)).count() as i32;
    score += overlap * 120 - (c_words.len() as i32) * 10;

    let lower_cand = candidate.to_lowercase();
    if lower_cand.contains("(series)")
        || lower_cand.contains("(character)")
        || lower_cand.contains("soundtrack")
    {
        score -= 400;
    }
    score
}

fn percent_encode(input: &str, space_as_plus: bool) -> String {
    let mut encoded = String::with_capacity(input.len());
    for byte in input.as_bytes() {
        if byte.is_ascii_alphanumeric() || matches!(byte, b'-' | b'_' | b'.' | b'~') {
            encoded.push(char::from(*byte));
        } else if space_as_plus && *byte == b' ' {
            encoded.push('+');
        } else {
            encoded.push('%');
            encoded.push(hex_digit(byte >> 4));
            encoded.push(hex_digit(byte & 0x0f));
        }
    }
    encoded
}

pub fn url_encode_segment(segment: &str) -> String {
    percent_encode(segment, false)
}

fn form_url_encode(value: &str) -> String {
    percent_encode(value, true)
}

fn hex_digit(nibble: u8) -> char {
    match nibble {
        0..=9 => char::from(b'0' + nibble),
        10..=15 => char::from(b'A' + (nibble - 10)),
        _ => unreachable!(),
    }
}

fn valid_program_id(program_id: Option<&str>) -> Option<String> {
    let id = program_id?.trim();
    if id.len() == 16 && id.bytes().all(|byte| byte.is_ascii_hexdigit()) {
        Some(id.to_ascii_uppercase())
    } else {
        None
    }
}

fn looks_like_hex_id(value: &str) -> bool {
    let trimmed = value.trim();
    let hex = trimmed
        .strip_prefix("0x")
        .or_else(|| trimmed.strip_prefix("0X"))
        .unwrap_or(trimmed);
    !hex.is_empty() && hex.len() >= 12 && hex.bytes().all(|byte| byte.is_ascii_hexdigit())
}

fn is_direct_https_url(query: &str) -> bool {
    query.starts_with("https://") && !query.chars().any(|ch| ch.is_whitespace() || ch.is_control())
}

fn classic_libretro_systems(console: Option<ConsoleId>) -> &'static [&'static str] {
    match console {
        Some(ConsoleId::GameBoy) => &["Nintendo - Game Boy"],
        Some(ConsoleId::GameBoyColor) => &["Nintendo - Game Boy Color"],
        Some(ConsoleId::GameBoyAdvance) => &["Nintendo - Game Boy Advance"],
        Some(ConsoleId::Ds) => &["Nintendo - Nintendo DS"],
        Some(ConsoleId::Nintendo3Ds) => &["Nintendo - Nintendo 3DS"],
        None => &[
            "Nintendo - Game Boy Advance",
            "Nintendo - Game Boy Color",
            "Nintendo - Game Boy",
        ],
        _ => &[],
    }
}

fn classic_libretro_urls(query: &str, console: Option<ConsoleId>) -> Vec<String> {
    let trimmed = query.trim();
    if trimmed.is_empty() {
        return Vec::new();
    }
    let systems = classic_libretro_systems(console);
    if systems.is_empty() {
        return Vec::new();
    }

    let mut title_variants = Vec::new();
    title_variants.push(trimmed.to_owned());
    let stripped = strip_title_tags(trimmed);
    if !stripped.is_empty() && stripped != trimmed {
        title_variants.push(stripped);
    }

    let mut names = Vec::new();
    for base in &title_variants {
        if base.contains('(') {
            if !names.contains(base) {
                names.push(base.clone());
            }
        } else {
            for candidate in [
                base.clone(),
                format!("{base} (USA)"),
                format!("{base} (World)"),
                format!("{base} (USA, Europe)"),
                format!("{base} (Europe)"),
                format!("{base} (Japan)"),
            ] {
                if !names.contains(&candidate) {
                    names.push(candidate);
                }
            }
        }
    }

    let mut urls = Vec::new();
    for system in systems {
        let sys_enc = url_encode_segment(system);
        for name in &names {
            let file_enc = url_encode_segment(&sanitize_libretro_name(name));
            let url = format!(
                "https://thumbnails.libretro.com/{sys_enc}/Named_Boxarts/{file_enc}.png"
            );
            if !urls.contains(&url) {
                urls.push(url);
            }
        }
    }
    urls
}

fn eden_boxart_urls(titles: &[String]) -> Vec<String> {
    let mut urls = Vec::new();
    for title in titles {
        for candidate in [title.clone(), strip_title_tags(title)] {
            let slug = normalize_game_slug(&candidate);
            if !slug.is_empty() {
                let url = format!(
                    "https://raw.githubusercontent.com/eden-emulator/boxart/refs/heads/master/img/{slug}.png"
                );
                if !urls.contains(&url) {
                    urls.push(url);
                }
            }
        }
    }
    urls
}

fn switch_program_id_urls(id: &str) -> [String; 2] {
    [
        format!("https://raw.githubusercontent.com/mushymeow/eglantine-covers/main/{id}.png"),
        format!("https://tinfoil.media/ti/{id}/512/512/"),
    ]
}

pub fn candidate_urls(
    query: &str,
    console: Option<ConsoleId>,
    program_id: Option<&str>,
) -> Vec<String> {
    let trimmed = query.trim();
    if is_direct_https_url(trimmed) {
        return vec![trimmed.to_owned()];
    }

    let mut urls = Vec::new();
    let mut push_unique = |url: String| {
        if !urls.contains(&url) {
            urls.push(url);
        }
    };

    if matches!(console, None | Some(ConsoleId::Switch | ConsoleId::Switch2)) {
        if let Some(id) = valid_program_id(program_id) {
            for url in switch_program_id_urls(&id) {
                push_unique(url);
            }
        }
        let resolved = resolve_game_name_alias(trimmed, program_id);
        if !resolved.is_empty() {
            for url in eden_boxart_urls(&[resolved]) {
                push_unique(url);
            }
        }
    }

    for url in classic_libretro_urls(trimmed, console) {
        push_unique(url);
    }

    urls
}

fn build_curl_args<'a>(url: &'a str, max_size: &'a str) -> [&'a str; 16] {
    [
        "-fsSL",
        "-g",
        "--proto",
        "=https",
        "--proto-redir",
        "=https",
        "-A",
        "Eglantine",
        "--connect-timeout",
        "8",
        "--max-time",
        "15",
        "--max-filesize",
        max_size,
        "--",
        url,
    ]
}

fn read_bounded(reader: impl io::Read, max_bytes: usize) -> io::Result<Option<Vec<u8>>> {
    use std::io::Read;
    let mut bytes = Vec::new();
    let limit = (max_bytes as u64).saturating_add(1);
    reader.take(limit).read_to_end(&mut bytes)?;
    if bytes.len() > max_bytes {
        return Ok(None);
    }
    Ok(Some(bytes))
}

fn http_get(url: &str, max_bytes: usize) -> Result<Option<Vec<u8>>, String> {
    use std::process::Stdio;

    let max_size = max_bytes.to_string();
    let mut command = Command::new("curl");
    command
        .args(build_curl_args(url, &max_size))
        .stdin(Stdio::null())
        .stdout(Stdio::piped())
        .stderr(Stdio::null());
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        command.creation_flags(CREATE_NO_WINDOW);
    }
    let mut child = command
        .spawn()
        .map_err(|error| format!("Could not run curl to fetch cover art: {error}"))?;
    let Some(stdout) = child.stdout.take() else {
        let _ = child.kill();
        let _ = child.wait();
        return Err("Could not capture curl stdout for cover art".into());
    };
    let bytes = match read_bounded(stdout, max_bytes) {
        Ok(Some(bytes)) => bytes,
        Ok(None) | Err(_) => {
            let _ = child.kill();
            let _ = child.wait();
            return Ok(None);
        }
    };
    let status = child
        .wait()
        .map_err(|error| format!("Could not wait for curl cover art fetch: {error}"))?;
    if !status.success() || bytes.is_empty() {
        return Ok(None);
    }
    Ok(Some(bytes))
}

fn try_fetch_cover(
    cache_dir: &Path,
    game_path: &Path,
    url: &str,
    last_error: &mut Option<String>,
) -> Result<Option<PathBuf>, String> {
    let Some(bytes) = http_get(url, MAX_COVER_BYTES)? else {
        return Ok(None);
    };
    match validate_and_cache_cover(cache_dir, game_path, &bytes) {
        Ok(path) => Ok(Some(path)),
        Err(error) => {
            *last_error = Some(error);
            Ok(None)
        }
    }
}

fn build_switchicon_queries(titles: &[String]) -> Vec<String> {
    let mut queries = Vec::new();
    let mut push = |value: String| {
        let trimmed = value.trim();
        if !trimmed.is_empty() && !queries.iter().any(|existing| existing == trimmed) {
            queries.push(trimmed.to_owned());
        }
    };

    for title in titles {
        push(title.clone());
        let stripped = strip_title_tags(title);
        if !stripped.is_empty() {
            push(stripped.clone());
            if let Some((prefix, _)) = stripped.split_once(':') {
                push(prefix.to_owned());
            }
        }
        if let Some((prefix, _)) = title.split_once(':') {
            push(prefix.to_owned());
        }
    }
    queries
}

fn search_switchiconshowdown(
    cache_dir: &Path,
    game_path: &Path,
    titles: &[String],
    last_error: &mut Option<String>,
) -> Result<Option<PathBuf>, String> {
    let queries = build_switchicon_queries(titles);
    if queries.is_empty() {
        return Ok(None);
    }

    let mut candidates = Vec::new();
    let mut matched_query = String::new();
    for query in &queries {
        let search_url = format!(
            "https://switchiconshowdown.com/search.php?query={}",
            form_url_encode(query)
        );
        let Some(body) = http_get(&search_url, MAX_HTML_BYTES)? else {
            continue;
        };
        let html = String::from_utf8_lossy(&body);
        let parsed = parse_switchicon_results(&html);
        if !parsed.is_empty() {
            candidates = parsed;
            matched_query = query.clone();
            break;
        }
    }

    if candidates.is_empty() {
        return Ok(None);
    }

    let primary_query = titles.first().map(String::as_str).unwrap_or(&matched_query);
    let mut scored: Vec<(i32, u32)> = candidates
        .into_iter()
        .filter_map(|(id, title)| {
            let score = score_candidate_title(&title, primary_query)
                .max(score_candidate_title(&title, &matched_query));
            (score >= MIN_CANDIDATE_SCORE).then_some((score, id))
        })
        .collect();
    scored.sort_by_key(|a| std::cmp::Reverse(a.0));

    for &(_, id) in scored.iter().take(MAX_ICON_DOWNLOADS) {
        for url in [
            format!("https://switchiconshowdown.com/images/{id}.png"),
            format!("https://switchiconshowdown.com/images/100/{id}.png"),
        ] {
            if let Some(path) = try_fetch_cover(cache_dir, game_path, &url, last_error)? {
                return Ok(Some(path));
            }
        }
    }
    Ok(None)
}

pub fn pull_online_cover(
    cache_dir: &Path,
    game_path: &Path,
    query: &str,
    console: Option<ConsoleId>,
    program_id: Option<&str>,
) -> Result<PathBuf, String> {
    let trimmed = query.trim();
    let mut last_error = None;

    if is_direct_https_url(trimmed) {
        if let Some(path) = try_fetch_cover(cache_dir, game_path, trimmed, &mut last_error)? {
            return Ok(path);
        }
        return Err(last_error.unwrap_or_else(|| {
            "Could not download a valid PNG/JPG/WebP cover from that URL.".into()
        }));
    }

    let resolved = resolve_game_name_alias(trimmed, program_id);
    let valid_id = valid_program_id(program_id);
    if resolved.is_empty() && valid_id.is_none() {
        return Err("Enter a game title or https:// image URL to pull cover art.".into());
    }

    if matches!(console, None | Some(ConsoleId::Switch | ConsoleId::Switch2)) {
        let mut switch_titles = Vec::new();
        if !resolved.is_empty() {
            switch_titles.push(resolved.clone());
        }

        if let Some(id) = &valid_id {
            for url in switch_program_id_urls(id) {
                if let Some(path) = try_fetch_cover(cache_dir, game_path, &url, &mut last_error)? {
                    return Ok(path);
                }
            }

            let txt_url = format!(
                "https://raw.githubusercontent.com/mushymeow/eglantine-covers/main/{id}.txt"
            );
            if let Some(bytes) = http_get(&txt_url, MAX_TITLE_TXT_BYTES)? {
                let official = String::from_utf8_lossy(&bytes).trim().to_owned();
                if !official.is_empty() && !switch_titles.contains(&official) {
                    switch_titles.insert(0, official);
                }
            }
        }

        if let Some(path) =
            search_switchiconshowdown(cache_dir, game_path, &switch_titles, &mut last_error)?
        {
            return Ok(path);
        }

        for url in eden_boxart_urls(&switch_titles) {
            if let Some(path) = try_fetch_cover(cache_dir, game_path, &url, &mut last_error)? {
                return Ok(path);
            }
        }
    }

    for url in classic_libretro_urls(trimmed, console) {
        if let Some(path) = try_fetch_cover(cache_dir, game_path, &url, &mut last_error)? {
            return Ok(path);
        }
    }

    Err(last_error.unwrap_or_else(|| {
        "No matching cover art found online. Refine the title, paste an https:// image URL, or choose a local image file."
            .into()
    }))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;

    #[test]
    fn sanitizes_libretro_forbidden_characters() {
        assert_eq!(
            sanitize_libretro_name("  Title: A/B & C*?<D>|\"E\"\\`F`  "),
            "Title_ A_B _ C___D___E___F_"
        );
    }

    #[test]
    fn strips_title_tags_and_collapses_spaces() {
        assert_eq!(
            strip_title_tags("  Super Mario World (USA) [!]  "),
            "Super Mario World"
        );
        assert_eq!(strip_title_tags("Metroid Zero Mission"), "Metroid Zero Mission");
    }

    #[test]
    fn encodes_url_segments_for_utf8_and_spaces() {
        assert_eq!(
            url_encode_segment("Nintendo - Game Boy Advance"),
            "Nintendo%20-%20Game%20Boy%20Advance"
        );
        assert_eq!(url_encode_segment("Pokémon"), "Pok%C3%A9mon");
    }

    #[test]
    fn normalizes_game_slugs_and_resolves_upstream_aliases() {
        assert_eq!(
            normalize_game_slug("Pokémon Legends: Z-A_Demo!"),
            "pokemon-legends-z-a-demo"
        );
        assert_eq!(resolve_game_name_alias("mkw", None), "Mario Kart World");
        assert_eq!(resolve_game_name_alias("DKB", None), "Donkey Kong Bananza");
        assert_eq!(
            resolve_game_name_alias("botw", None),
            "The Legend of Zelda: Breath of the Wild"
        );
        assert_eq!(
            resolve_game_name_alias("0400c3f00006e000", Some("0400c3f00006e000")),
            "Mario Kart World"
        );
        assert_eq!(
            resolve_game_name_alias("Donkey_Kong_Bananza", None),
            "Donkey Kong Bananza"
        );
    }

    #[test]
    fn parses_and_scores_switchiconshowdown_search_results() {
        let html = r#"
            <table>
            <tr><td><a href='./detail.php?id=13566'><img src='./images/100/13566.png' width=100 height=100></a></td><td><center>Mario Kart World</center></td><td><center>172</center></td></tr>
            <tr><td><a href='./detail.php?id=13581'><img src='./images/100/13581.png' width=100 height=100></a></td><td><center>Donkey Kong Bananza &amp; Soundtrack (Series)</center></td><td><center>237</center></td></tr>
            <tr><td><a href='./detail.php?id=99999'><img src='./images/100/99999.png'></a></td><td><center>Pokémon&#039;s Quest</center></td></tr>
            </table>
        "#;
        let results = parse_switchicon_results(html);
        assert_eq!(
            results,
            vec![
                (13566, "Mario Kart World".to_owned()),
                (13581, "Donkey Kong Bananza & Soundtrack (Series)".to_owned()),
                (99999, "Pokémon's Quest".to_owned()),
            ]
        );

        assert_eq!(score_candidate_title("Mario Kart World", "Mario Kart World"), 1000);
        assert!(score_candidate_title("Mario Kart World", "Mario Kart World") >= MIN_CANDIDATE_SCORE);
        assert!(
            score_candidate_title("Donkey Kong Bananza (Series)", "Donkey Kong Bananza")
                < score_candidate_title("Donkey Kong Bananza", "Donkey Kong Bananza")
        );
        assert!(
            score_candidate_title("Donkey Kong Bananza Soundtrack", "Donkey Kong Bananza")
                < score_candidate_title("Donkey Kong Bananza", "Donkey Kong Bananza")
        );
    }

    #[test]
    fn builds_candidate_urls_for_direct_https_program_id_and_consoles() {
        assert_eq!(
            candidate_urls("  https://example.com/box.png  ", Some(ConsoleId::Switch), None),
            vec!["https://example.com/box.png"]
        );

        let switch_urls = candidate_urls("Demo Game", Some(ConsoleId::Switch), Some("0100123400000000"));
        assert_eq!(
            switch_urls[0],
            "https://raw.githubusercontent.com/mushymeow/eglantine-covers/main/0100123400000000.png"
        );
        assert_eq!(
            switch_urls[1],
            "https://tinfoil.media/ti/0100123400000000/512/512/"
        );
        assert!(switch_urls.iter().any(|url| {
            url == "https://raw.githubusercontent.com/eden-emulator/boxart/refs/heads/master/img/demo-game.png"
        }));
        assert!(!switch_urls.iter().any(|url| url.contains("thumbnails.libretro.com")));

        let gba_urls = candidate_urls("Advance Wars (USA) [!]", Some(ConsoleId::GameBoyAdvance), Some("0100123400000000"));
        assert!(!gba_urls.iter().any(|url| url.contains("tinfoil.media")));
        assert!(!gba_urls.iter().any(|url| url.contains("eglantine-covers")));
        assert!(gba_urls.iter().any(|url| {
            url == "https://thumbnails.libretro.com/Nintendo%20-%20Game%20Boy%20Advance/Named_Boxarts/Advance%20Wars%20%28USA%29%20%5B%21%5D.png"
        }));
        assert!(gba_urls.iter().any(|url| {
            url == "https://thumbnails.libretro.com/Nintendo%20-%20Game%20Boy%20Advance/Named_Boxarts/Advance%20Wars%20%28USA%29.png"
        }));

        let unsupported_urls = candidate_urls("Demo", Some(ConsoleId::Wii), None);
        assert!(unsupported_urls.is_empty());
    }

    #[test]
    fn validates_and_caches_valid_and_invalid_cover_bytes() {
        let scratch = tempfile::tempdir().unwrap();
        let cache = scratch.path().join("covers");
        let game = scratch.path().join("demo.nsp");

        assert!(validate_and_cache_cover(&cache, &game, &[]).is_err());
        assert!(validate_and_cache_cover(&cache, &game, b"not-an-image").is_err());

        let mut png = io::Cursor::new(Vec::new());
        image::DynamicImage::new_rgba8(2, 2)
            .write_to(&mut png, image::ImageFormat::Png)
            .unwrap();
        let bytes = png.into_inner();
        let cached = validate_and_cache_cover(&cache, &game, &bytes).unwrap();
        assert_eq!(cached.parent(), Some(cache.as_path()));
        assert_eq!(cached.extension().and_then(|ext| ext.to_str()), Some("png"));
        assert_eq!(fs::read(cached).unwrap(), bytes);
    }

    #[test]
    fn curl_args_restrict_protocols_and_redirects_to_https() {
        let args = build_curl_args("https://example.com/box.png", "1048576");
        assert_eq!(
            args,
            [
                "-fsSL",
                "-g",
                "--proto",
                "=https",
                "--proto-redir",
                "=https",
                "-A",
                "Eglantine",
                "--connect-timeout",
                "8",
                "--max-time",
                "15",
                "--max-filesize",
                "1048576",
                "--",
                "https://example.com/box.png",
            ]
        );
    }

    #[test]
    fn read_bounded_rejects_streams_exceeding_cap() {
        let exact = read_bounded(io::Cursor::new(vec![1u8; 8]), 8).unwrap();
        assert_eq!(exact.as_deref(), Some(&[1u8; 8][..]));

        let oversized = read_bounded(io::Cursor::new(vec![1u8; 9]), 8).unwrap();
        assert_eq!(oversized, None);
    }
}
