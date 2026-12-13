use serde::Serialize;
use std::f32::consts::PI;
use std::io::Read;
use std::process::{Command, Stdio};
use std::sync::mpsc::SyncSender;
use std::thread;
use std::time::Duration;

use crate::proto::{MSG_AUDIO_META, MSG_AUDIO_SPECTRUM};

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

/// 10x faster ~31 FPS PipeWire monitor spectrum thread (precomputed Hann + Goertzel LUTs!)
pub fn spawn_spectrum_thread(tx: SyncSender<(u8, Vec<u8>)>) {
    thread::spawn(move || {
        const N: usize = 512;
        const BAND_FREQS: [f32; 16] = [
            65.0, 95.0, 140.0, 200.0, 290.0, 420.0, 600.0, 850.0,
            1200.0, 1650.0, 2250.0, 3000.0, 3900.0, 4900.0, 5800.0, 6800.0,
        ];

        // Precompute Hann window & Goertzel 2*cos(omega) ONCE (zero trig in hot loop!)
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

/// Poll PipeWire volume + MPRIS now-playing metadata and push ONLY on change or periodic refresh
pub fn spawn_media_meta_thread(tx: SyncSender<(u8, Vec<u8>)>) {
    thread::spawn(move || {
        let mut last_json = Vec::new();
        let mut tick: u32 = 0;
        loop {
            let (vol, muted) = get_wpctl_volume();
            let (has_media, title, artist, album, app, playing, pos_s, len_s) = get_mpris_meta();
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
            if let Ok(json) = serde_json::to_vec(&meta) {
                if json != last_json || tick % 6 == 0 {
                    last_json = json.clone();
                    let _ = tx.try_send((MSG_AUDIO_META, json));
                }
            }
            tick = tick.wrapping_add(1);
            thread::sleep(Duration::from_millis(800));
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

fn active_mpris_bus() -> Option<String> {
    let out = Command::new("dbus-send")
        .args([
            "--session",
            "--dest=org.freedesktop.DBus",
            "--type=method_call",
            "--print-reply",
            "/org/freedesktop/DBus",
            "org.freedesktop.DBus.ListNames",
        ])
        .output()
        .ok()?;
    let text = String::from_utf8_lossy(&out.stdout);
    for line in text.lines() {
        if let Some(start) = line.find("org.mpris.MediaPlayer2.") {
            return Some(line[start..].trim_end_matches('"').to_string());
        }
    }
    None
}

fn get_mpris_meta() -> (bool, String, String, String, String, bool, i32, i32) {
    let Some(bus) = active_mpris_bus() else {
        return (false, String::new(), String::new(), String::new(), "PC AUDIO".into(), false, 0, 0);
    };
    let app = bus
        .trim_start_matches("org.mpris.MediaPlayer2.")
        .split('.')
        .next()
        .unwrap_or("MEDIA")
        .to_uppercase();

    let playing = Command::new("gdbus")
        .args([
            "call", "--session",
            "--dest", &bus,
            "--object-path", "/org/mpris/MediaPlayer2",
            "--method", "org.freedesktop.DBus.Properties.Get",
            "org.mpris.MediaPlayer2.Player", "PlaybackStatus",
        ])
        .output()
        .map(|o| String::from_utf8_lossy(&o.stdout).contains("Playing"))
        .unwrap_or(false);

    let mut title = String::new();
    let mut artist = String::new();
    let mut album = String::new();
    let mut len_s: i32 = 0;
    if let Ok(o) = Command::new("gdbus")
        .args([
            "call", "--session",
            "--dest", &bus,
            "--object-path", "/org/mpris/MediaPlayer2",
            "--method", "org.freedesktop.DBus.Properties.Get",
            "org.mpris.MediaPlayer2.Player", "Metadata",
        ])
        .output()
    {
        let s = String::from_utf8_lossy(&o.stdout);
        title = extract_gdbus_str(&s, "xesam:title").unwrap_or_default();
        artist = extract_gdbus_str(&s, "xesam:artist").unwrap_or_default();
        album = extract_gdbus_str(&s, "xesam:album").unwrap_or_default();
        if let Some(us) = extract_gdbus_i64(&s, "mpris:length") {
            len_s = (us / 1_000_000) as i32;
        }
    }

    let mut pos_s: i32 = 0;
    if let Ok(o) = Command::new("gdbus")
        .args([
            "call", "--session",
            "--dest", &bus,
            "--object-path", "/org/mpris/MediaPlayer2",
            "--method", "org.freedesktop.DBus.Properties.Get",
            "org.mpris.MediaPlayer2.Player", "Position",
        ])
        .output()
    {
        let s = String::from_utf8_lossy(&o.stdout);
        if let Some(us) = extract_first_i64(&s) {
            pos_s = (us / 1_000_000) as i32;
        }
    }

    let has_media = !title.is_empty();
    (has_media, title, artist, album, app, playing, pos_s, len_s)
}

fn extract_gdbus_i64(haystack: &str, key: &str) -> Option<i64> {
    let idx = haystack.find(key)?;
    extract_first_i64(&haystack[idx + key.len()..])
}

fn extract_first_i64(s: &str) -> Option<i64> {
    let mut started = false;
    let mut num = String::new();
    for ch in s.chars() {
        if ch.is_ascii_digit() {
            started = true;
            num.push(ch);
        } else if started {
            break;
        }
    }
    num.parse::<i64>().ok()
}

fn extract_gdbus_str(haystack: &str, key: &str) -> Option<String> {
    let idx = haystack.find(key)?;
    let rest = &haystack[idx + key.len()..];
    let first_q = rest.find('\'')?;
    let after = &rest[first_q + 1..];
    let after = after.strip_prefix('<').unwrap_or(after);
    let end_q = after.find('\'')?;
    Some(after[..end_q].to_string())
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
            if let Some(bus) = active_mpris_bus() {
                let method = match cmd {
                    "play_pause" => "org.mpris.MediaPlayer2.Player.PlayPause",
                    "next" => "org.mpris.MediaPlayer2.Player.Next",
                    _ => "org.mpris.MediaPlayer2.Player.Previous",
                };
                let _ = Command::new("gdbus")
                    .args([
                        "call", "--session",
                        "--dest", &bus,
                        "--object-path", "/org/mpris/MediaPlayer2",
                        "--method", method,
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
            // Brief 150ms delay avoids accidental immediate wake on key/USB activity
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
