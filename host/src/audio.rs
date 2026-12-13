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
    pub title: String,
    pub artist: String,
    pub app: String,
    pub playing: bool,
    pub vol: i32,
    pub muted: bool,
}

/// Spawn a ~30 FPS PipeWire monitor spectrum thread -> sends raw 16-byte bar frames
pub fn spawn_spectrum_thread(tx: SyncSender<(u8, Vec<u8>)>) {
    thread::spawn(move || loop {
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

        const N: usize = 512;
        let mut raw = [0u8; N * 2];
        const BAND_FREQS: [f32; 16] = [
            65.0, 95.0, 140.0, 200.0, 290.0, 420.0, 600.0, 850.0,
            1200.0, 1650.0, 2250.0, 3000.0, 3900.0, 4900.0, 5800.0, 6800.0,
        ];

        let mut samples = [0.0f32; N];
        let mut bars = [0u8; 16];

        while stdout.read_exact(&mut raw).is_ok() {
            for i in 0..N {
                let s = i16::from_le_bytes([raw[i * 2], raw[i * 2 + 1]]) as f32 / 32768.0;
                let w = 0.5 * (1.0 - (2.0 * PI * i as f32 / (N as f32 - 1.0)).cos());
                samples[i] = s * w;
            }

            for (b, &freq) in BAND_FREQS.iter().enumerate() {
                let k = (0.5 + (N as f32 * freq) / 16000.0).floor();
                let omega = (2.0 * PI * k) / N as f32;
                let coeff = 2.0 * omega.cos();
                let (mut q1, mut q2) = (0.0f32, 0.0f32);
                for &x in &samples {
                    let q0 = coeff * q1 - q2 + x;
                    q2 = q1;
                    q1 = q0;
                }
                let power = (q1 * q1 + q2 * q2 - q1 * q2 * coeff).max(0.0);
                let mag = power.sqrt() / (N as f32 * 0.25);
                let db = 20.0 * (mag + 1e-6).log10();
                let norm = ((db + 52.0) / 48.0).clamp(0.0, 1.0).sqrt();
                bars[b] = (norm * 255.0) as u8;
            }

            let _ = tx.try_send((MSG_AUDIO_SPECTRUM, bars.to_vec()));
        }

        let _ = child.kill();
        let _ = child.wait();
        thread::sleep(Duration::from_secs(2));
    });
}

/// Poll PipeWire volume + MPRIS now-playing metadata and push to ESP32
pub fn spawn_media_meta_thread(tx: SyncSender<(u8, Vec<u8>)>) {
    thread::spawn(move || loop {
        let (vol, muted) = get_wpctl_volume();
        let (title, artist, app, playing) = get_mpris_meta();
        let meta = AudioMeta {
            title,
            artist,
            app,
            playing,
            vol,
            muted,
        };
        if let Ok(json) = serde_json::to_vec(&meta) {
            let _ = tx.try_send((MSG_AUDIO_META, json));
        }
        thread::sleep(Duration::from_millis(1200));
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

fn get_mpris_meta() -> (String, String, String, bool) {
    let Some(bus) = active_mpris_bus() else {
        return ("Nothing Playing".into(), "PipeWire Ready".into(), "PC AUDIO".into(), false);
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
    }
    if title.is_empty() {
        title = format!("{} Active", app);
    }
    (title, artist, app, playing)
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
