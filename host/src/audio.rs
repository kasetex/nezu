use serde::Serialize;
use std::f32::consts::PI;
use std::io::Read;
use std::path::Path;
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::mpsc::SyncSender;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

use crate::proto::{MSG_ART_CHUNK, MSG_ART_CLEAR, MSG_AUDIO_META, MSG_AUDIO_SPECTRUM};

pub const ART_DIM: usize = 160;
pub const ART_PIXELS: usize = ART_DIM * ART_DIM;
pub const ART_BYTES: usize = ART_PIXELS * 2;
const ART_CHUNK_PIXELS: usize = 1850; // 6 + 3700 = 3706 bytes < 4096 MAX_PAYLOAD

#[derive(Debug, Clone, Serialize)]
pub struct AudioMeta {
    pub has_media: bool,
    pub title: String,
    pub artist: String,
    pub album: String,
    pub app: String,
    pub playing: bool,
    pub pos_s: i32,
    pub len_s: i32,
    pub vol: i32,
    pub muted: bool,
}

#[derive(Debug, Clone, Default)]
struct MprisSnapshot {
    bus: String,
    app: String,
    playing: bool,
    title: String,
    artist: String,
    album: String,
    art_url: String,
    trackid: String,
    pos_us: i64,
    len_us: i64,
}

#[derive(Default)]
struct ArtCache {
    gen: u16,
    url: String,
    rgb565: Option<Vec<u8>>,
}

/// 10x faster ~31 FPS PipeWire monitor spectrum thread (precomputed Hann + Goertzel LUTs!)
pub fn spawn_spectrum_thread(tx: SyncSender<(u8, Vec<u8>)>) {
    thread::spawn(move || {
        const N: usize = 512;
        const BAND_FREQS: [f32; 16] = [
            65.0, 95.0, 140.0, 200.0, 290.0, 420.0, 600.0, 850.0,
            1200.0, 1650.0, 2250.0, 3000.0, 3900.0, 4900.0, 5800.0, 6800.0,
        ];

        let mut hann = [0.0f32; N];
        for i in 0..N {
            hann[i] = 0.5 * (1.0 - (2.0 * PI * i as f32 / (N as f32 - 1.0)).cos()) / 32768.0;
        }
        let mut coeffs = [0.0f32; 16];
        for (b, &freq) in BAND_FREQS.iter().enumerate() {
            let k = (0.5 + (N as f32 * freq) / 16000.0).floor();
            let omega = (2.0 * PI * k) / N as f32;
            coeffs[b] = 2.0 * omega.cos();
        }

        let mut raw = [0u8; N * 2];
        let mut samples = [0.0f32; N];
        let mut bars = [0u8; 16];
        let inv_scale = 1.0 / (N as f32 * 0.25);

        loop {
            let child = Command::new("pw-record")
                .args([
                    "--rate", "16000",
                    "--channels", "1",
                    "--format", "s16",
                    "-P", "stream.capture.sink=true",
                    "-",
                ])
                .stdout(Stdio::piped())
                .stderr(Stdio::null())
                .spawn();

            let mut child = match child {
                Ok(c) => c,
                Err(_) => {
                    thread::sleep(Duration::from_secs(3));
                    continue;
                }
            };

            let Some(mut stdout) = child.stdout.take() else {
                thread::sleep(Duration::from_secs(2));
                continue;
            };

            while stdout.read_exact(&mut raw).is_ok() {
                for i in 0..N {
                    let s = i16::from_le_bytes([raw[i * 2], raw[i * 2 + 1]]) as f32;
                    samples[i] = s * hann[i];
                }

                for b in 0..16 {
                    let coeff = coeffs[b];
                    let (mut q1, mut q2) = (0.0f32, 0.0f32);
                    for &x in &samples {
                        let q0 = coeff * q1 - q2 + x;
                        q2 = q1;
                        q1 = q0;
                    }
                    let power = (q1 * q1 + q2 * q2 - q1 * q2 * coeff).max(0.0);
                    let mag = power.sqrt() * inv_scale;
                    let db = 20.0 * (mag + 1e-6).log10();
                    let norm = ((db + 52.0) / 48.0).clamp(0.0, 1.0).sqrt();
                    bars[b] = (norm * 255.0) as u8;
                }

                let _ = tx.try_send((MSG_AUDIO_SPECTRUM, bars.to_vec()));
            }

            let _ = child.kill();
            let _ = child.wait();
            thread::sleep(Duration::from_secs(2));
        }
    });
}

fn send_art_chunks(tx: &SyncSender<(u8, Vec<u8>)>, gen: u16, rgb565: &[u8]) {
    if rgb565.len() != ART_BYTES {
        return;
    }
    let mut off_px: usize = 0;
    while off_px < ART_PIXELS {
        let count_px = (ART_PIXELS - off_px).min(ART_CHUNK_PIXELS);
        let mut payload = Vec::with_capacity(6 + count_px * 2);
        payload.extend_from_slice(&gen.to_le_bytes());
        payload.extend_from_slice(&(off_px as u16).to_le_bytes());
        payload.extend_from_slice(&(count_px as u16).to_le_bytes());
        payload.extend_from_slice(&rgb565[off_px * 2..(off_px + count_px) * 2]);
        let _ = tx.send((MSG_ART_CHUNK, payload));
        off_px += count_px;
        // Pace slightly so ESP32-S3 USB-Serial/JTAG FIFO absorbs 50KB cleanly (~80ms total)
        thread::sleep(Duration::from_millis(5));
    }
}

fn find_art_helper() -> String {
    let mut candidates = Vec::new();
    if let Ok(exe) = std::env::current_exe() {
        if let Some(repo) = exe.parent().and_then(|p| p.parent()).and_then(|p| p.parent()).and_then(|p| p.parent()) {
            candidates.push(repo.join("scripts/nezu-art.py").to_string_lossy().to_string());
        }
    }
    if let Ok(home) = std::env::var("HOME") {
        candidates.push(format!("{}/Projects/nezu/scripts/nezu-art.py", home));
    }
    candidates.push("scripts/nezu-art.py".to_string());
    for p in &candidates {
        if Path::new(p).exists() {
            return p.clone();
        }
    }
    "scripts/nezu-art.py".to_string()
}

fn fetch_art_rgb565(url: &str) -> Option<Vec<u8>> {
    if url.is_empty() {
        return None;
    }
    let helper = find_art_helper();
    let out = Command::new("python3")
        .args([&helper, url])
        .stderr(Stdio::null())
        .output()
        .ok()?;
    if out.status.success() && out.stdout.len() == ART_BYTES {
        Some(out.stdout)
    } else {
        None
    }
}

/// Poll PipeWire volume + MPRIS now-playing metadata + real album art streaming
pub fn spawn_media_meta_thread(tx: SyncSender<(u8, Vec<u8>)>, link_gen: Arc<AtomicU64>) {
    thread::spawn(move || {
        let art_cache = Arc::new(Mutex::new(ArtCache::default()));
        let mut last_json = Vec::new();
        let mut last_art_url = String::new();
        let mut seen_link_gen: u64 = 0;
        let mut tick: u32 = 0;

        // Position estimator (handles players that report Position=0 while playing)
        let mut est_tid = String::new();
        let mut est_pos_us: i64 = 0;
        let mut est_stamp = Instant::now();

        loop {
            let (vol, muted) = get_wpctl_volume();
            let snap = pick_best_mpris_snapshot();

            let (has_media, title, artist, album, app, playing, pos_s, len_s, art_url) =
                if let Some(s) = snap {
                    let now = Instant::now();
                    let tid = format!("{}|{}", s.trackid, s.title);
                    let mut pos_us = s.pos_us;
                    if pos_us == 0 && tid == est_tid && s.playing {
                        pos_us = est_pos_us + now.duration_since(est_stamp).as_micros() as i64;
                    }
                    if s.len_us > 0 && pos_us > s.len_us {
                        pos_us = s.len_us;
                    }
                    est_tid = tid;
                    est_pos_us = pos_us;
                    est_stamp = now;

                    (
                        true,
                        s.title,
                        s.artist,
                        s.album,
                        s.app,
                        s.playing,
                        (pos_us / 1_000_000).max(0) as i32,
                        (s.len_us / 1_000_000).max(0) as i32,
                        s.art_url,
                    )
                } else {
                    est_tid.clear();
                    est_pos_us = 0;
                    (
                        false,
                        String::new(),
                        String::new(),
                        String::new(),
                        "PC AUDIO".into(),
                        false,
                        0,
                        0,
                        String::new(),
                    )
                };

            let meta = AudioMeta {
                has_media,
                title,
                artist,
                album,
                app,
                playing,
                pos_s,
                len_s,
                vol,
                muted,
            };

            let cur_link = link_gen.load(Ordering::Relaxed);
            let reconnected = cur_link != seen_link_gen;
            if reconnected {
                seen_link_gen = cur_link;
            }

            if let Ok(json) = serde_json::to_vec(&meta) {
                if reconnected || json != last_json || tick % 5 == 0 {
                    last_json = json.clone();
                    let _ = tx.try_send((MSG_AUDIO_META, json));
                }
            }

            // Trigger album art fetch / clear when track art URL changes
            if !has_media || art_url.is_empty() {
                if !last_art_url.is_empty() || reconnected {
                    last_art_url.clear();
                    if let Ok(mut c) = art_cache.lock() {
                        c.url.clear();
                        c.rgb565 = None;
                    }
                    let _ = tx.try_send((MSG_ART_CLEAR, Vec::new()));
                }
            } else if art_url != last_art_url {
                last_art_url = art_url.clone();
                let url_clone = art_url.clone();
                let cache_clone = art_cache.clone();
                let tx_clone = tx.clone();
                thread::spawn(move || {
                    if let Some(rgb565) = fetch_art_rgb565(&url_clone) {
                        let gen = if let Ok(mut c) = cache_clone.lock() {
                            c.gen = c.gen.wrapping_add(1).max(1);
                            c.url = url_clone.clone();
                            c.rgb565 = Some(rgb565.clone());
                            c.gen
                        } else {
                            return;
                        };
                        println!("[nezu] Streaming album art (gen={}, {} bytes)", gen, rgb565.len());
                        send_art_chunks(&tx_clone, gen, &rgb565);
                    }
                });
            } else if reconnected {
                // Device just reconnected over USB-C/Wi-Fi -> re-push cached album art immediately!
                let cache_clone = art_cache.clone();
                let tx_clone = tx.clone();
                thread::spawn(move || {
                    thread::sleep(Duration::from_millis(300));
                    let cached = cache_clone
                        .lock()
                        .ok()
                        .and_then(|c| c.rgb565.clone().map(|buf| (c.gen, buf)));
                    if let Some((gen, rgb565)) = cached {
                        println!("[nezu] Re-syncing album art to device (gen={})", gen);
                        send_art_chunks(&tx_clone, gen, &rgb565);
                    }
                });
            }

            tick = tick.wrapping_add(1);
            thread::sleep(Duration::from_millis(750));
        }
    });
}

fn get_wpctl_volume() -> (i32, bool) {
    if let Ok(o) = Command::new("wpctl")
        .args(["get-volume", "@DEFAULT_AUDIO_SINK@"])
        .output()
    {
        let s = String::from_utf8_lossy(&o.stdout);
        let muted = s.contains("MUTED");
        let vol = s
            .split_whitespace()
            .nth(1)
            .and_then(|v| v.parse::<f32>().ok())
            .map(|f| (f * 100.0).round() as i32)
            .unwrap_or(50)
            .clamp(0, 100);
        return (vol, muted);
    }
    (50, false)
}

fn list_mpris_buses() -> Vec<String> {
    let mut buses = Vec::new();
    let Ok(out) = Command::new("dbus-send")
        .args([
            "--session",
            "--dest=org.freedesktop.DBus",
            "--type=method_call",
            "--print-reply",
            "/org/freedesktop/DBus",
            "org.freedesktop.DBus.ListNames",
        ])
        .output()
    else {
        return buses;
    };
    let text = String::from_utf8_lossy(&out.stdout);
    for line in text.lines() {
        if let Some(start) = line.find("org.mpris.MediaPlayer2.") {
            let name = line[start..].trim_end_matches('"').trim();
            if !name.is_empty() && !name.ends_with("playerctld") {
                buses.push(name.to_string());
            }
        }
    }
    buses
}

fn query_mpris_bus(bus: &str) -> Option<MprisSnapshot> {
    let out = Command::new("gdbus")
        .args([
            "call",
            "--session",
            "--dest",
            bus,
            "--object-path",
            "/org/mpris/MediaPlayer2",
            "--method",
            "org.freedesktop.DBus.Properties.GetAll",
            "org.mpris.MediaPlayer2.Player",
        ])
        .output()
        .ok()?;
    if !out.status.success() {
        return None;
    }
    let s = String::from_utf8_lossy(&out.stdout);

    let status = parse_gvariant_str(&s, "PlaybackStatus").unwrap_or_default();
    let playing = status == "Playing";
    let title = parse_gvariant_str(&s, "xesam:title").unwrap_or_default();
    let artist = parse_gvariant_str_array(&s, "xesam:artist");
    let album = parse_gvariant_str(&s, "xesam:album").unwrap_or_default();
    let art_url = parse_gvariant_str(&s, "mpris:artUrl").unwrap_or_default();
    let trackid = parse_gvariant_str(&s, "mpris:trackid").unwrap_or_default();
    let len_us = parse_gvariant_i64(&s, "mpris:length").unwrap_or(0);
    let pos_us = parse_gvariant_i64(&s, "Position").unwrap_or(0);

    let app = bus
        .trim_start_matches("org.mpris.MediaPlayer2.")
        .split('.')
        .next()
        .unwrap_or("MEDIA")
        .to_uppercase();

    Some(MprisSnapshot {
        bus: bus.to_string(),
        app,
        playing,
        title,
        artist,
        album,
        art_url,
        trackid,
        pos_us,
        len_us,
    })
}

/// Choose best MPRIS player: Playing w/ title > Spotify w/ title > any w/ title
fn pick_best_mpris_snapshot() -> Option<MprisSnapshot> {
    let buses = list_mpris_buses();
    let mut best: Option<(i32, MprisSnapshot)> = None;

    for bus in buses {
        let Some(snap) = query_mpris_bus(&bus) else {
            continue;
        };
        if snap.title.is_empty() {
            continue;
        }
        let is_spotify = bus.to_ascii_lowercase().contains("spotify");
        let score = (if snap.playing { 100 } else { 0 }) + (if is_spotify { 20 } else { 0 });
        if best.as_ref().map(|(sc, _)| score > *sc).unwrap_or(true) {
            best = Some((score, snap));
        }
    }
    best.map(|(_, s)| s)
}

fn find_gvariant_value<'a>(haystack: &'a str, key: &str) -> Option<&'a str> {
    let pat1 = format!("'{}':", key);
    let pat2 = format!("\"{}\":", key);
    let (idx, pat_len) = if let Some(i) = haystack.find(&pat1) {
        (i, pat1.len())
    } else if let Some(i) = haystack.find(&pat2) {
        (i, pat2.len())
    } else {
        return None;
    };
    let mut rest = haystack[idx + pat_len..].trim_start();
    if let Some(stripped) = rest.strip_prefix('<') {
        rest = stripped.trim_start();
    }
    Some(rest)
}

fn parse_gvariant_quoted(s: &str) -> Option<(String, usize)> {
    let mut chars = s.char_indices();
    let (_, quote) = chars.next()?;
    if quote != '\'' && quote != '"' {
        return None;
    }
    let mut out = String::new();
    let mut escaped = false;
    for (idx, ch) in chars {
        if escaped {
            match ch {
                'n' => out.push(' '),
                'r' => {}
                't' => out.push(' '),
                other => out.push(other),
            }
            escaped = false;
        } else if ch == '\\' {
            escaped = true;
        } else if ch == quote {
            return Some((out, idx + ch.len_utf8()));
        } else {
            out.push(ch);
        }
    }
    None
}

fn parse_gvariant_str(haystack: &str, key: &str) -> Option<String> {
    let mut val = find_gvariant_value(haystack, key)?;
    // Handle typed prefixes like `objectpath '/com/spotify/...'` or `string '...'`
    if !val.starts_with('\'') && !val.starts_with('"') {
        if let Some(sp) = val.find(' ') {
            let candidate = val[sp + 1..].trim_start();
            if candidate.starts_with('\'') || candidate.starts_with('"') {
                val = candidate;
            }
        }
    }
    parse_gvariant_quoted(val).map(|(s, _)| s)
}

fn parse_gvariant_str_array(haystack: &str, key: &str) -> String {
    let Some(val) = find_gvariant_value(haystack, key) else {
        return String::new();
    };
    if let Some(mut rest) = val.strip_prefix('[') {
        let mut items = Vec::new();
        loop {
            rest = rest.trim_start();
            if rest.is_empty() || rest.starts_with(']') {
                break;
            }
            if let Some((item, used)) = parse_gvariant_quoted(rest) {
                if !item.is_empty() {
                    items.push(item);
                }
                rest = rest[used..].trim_start();
                if let Some(after_comma) = rest.strip_prefix(',') {
                    rest = after_comma;
                }
            } else {
                break;
            }
        }
        return items.join(", ");
    }
    parse_gvariant_str(haystack, key).unwrap_or_default()
}

fn parse_gvariant_i64(haystack: &str, key: &str) -> Option<i64> {
    let val = find_gvariant_value(haystack, key)?;
    let end = val.find(|c| c == '>' || c == ',' || c == '}').unwrap_or(val.len());
    let token = val[..end].split_whitespace().last()?;
    if let Ok(v) = token.parse::<i64>() {
        return Some(v);
    }
    if let Ok(v) = token.parse::<u64>() {
        return Some(v as i64);
    }
    token.parse::<f64>().ok().map(|f| f as i64)
}

pub fn handle_media_cmd(cmd: &str, val: i32) {
    match cmd {
        "vol" => {
            let pct = format!("{}%", val.clamp(0, 100));
            let _ = Command::new("wpctl")
                .args(["set-volume", "@DEFAULT_AUDIO_SINK@", &pct])
                .status();
        }
        "vol_step" => {
            let arg = if val >= 0 {
                format!("{}%+", val)
            } else {
                format!("{}%-", -val)
            };
            let _ = Command::new("wpctl")
                .args(["set-volume", "@DEFAULT_AUDIO_SINK@", &arg])
                .status();
        }
        "mute" => {
            let _ = Command::new("wpctl")
                .args(["set-mute", "@DEFAULT_AUDIO_SINK@", "toggle"])
                .status();
        }
        "play_pause" | "next" | "prev" => {
            let bus = pick_best_mpris_snapshot()
                .map(|s| s.bus)
                .or_else(|| list_mpris_buses().into_iter().next());
            if let Some(bus) = bus {
                let method = match cmd {
                    "play_pause" => "org.mpris.MediaPlayer2.Player.PlayPause",
                    "next" => "org.mpris.MediaPlayer2.Player.Next",
                    _ => "org.mpris.MediaPlayer2.Player.Previous",
                };
                let _ = Command::new("gdbus")
                    .args([
                        "call",
                        "--session",
                        "--dest",
                        &bus,
                        "--object-path",
                        "/org/mpris/MediaPlayer2",
                        "--method",
                        method,
                    ])
                    .status();
            }
        }
        _ => {}
    }
}

pub fn handle_pc_cmd(cmd: &str, display_env: &str) {
    let disp = if display_env.is_empty() { ":0" } else { display_env };
    match cmd {
        "screen_off" => {
            thread::sleep(Duration::from_millis(150));
            let _ = Command::new("xset")
                .env("DISPLAY", disp)
                .args(["dpms", "force", "off"])
                .status();
        }
        "screen_wake" => {
            let _ = Command::new("xset")
                .env("DISPLAY", disp)
                .args(["dpms", "force", "on"])
                .status();
        }
        "lock" => {
            let _ = Command::new("cinnamon-screensaver-command")
                .env("DISPLAY", disp)
                .arg("-l")
                .status();
        }
        "mute" => {
            let _ = Command::new("wpctl")
                .args(["set-mute", "@DEFAULT_AUDIO_SINK@", "toggle"])
                .status();
        }
        _ => {}
    }
}
