use serde::Serialize;
use std::io::{BufRead, BufReader};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::mpsc::SyncSender;
use std::thread;
use std::time::{Duration, SystemTime, UNIX_EPOCH};

use crate::proto::MSG_NOTIF_PUSH;

static NEXT_ID: AtomicU32 = AtomicU32::new(1);

#[derive(Debug, Serialize)]
struct NotifPayload {
    id: u32,
    app: String,
    title: String,
    body: String,
    time: String,
    urgency: u8,
}

/// Zero-subprocess fast local HH:MM formatter using cached UTC offset
pub fn fast_local_hhmm(tz_offset_secs: i64) -> String {
    let secs = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs() as i64)
        .unwrap_or(0)
        + tz_offset_secs;
    let day_secs = secs.rem_euclid(86400);
    let h = day_secs / 3600;
    let m = (day_secs % 3600) / 60;
    format!("{:02}:{:02}", h, m)
}

pub fn detect_tz_offset_secs() -> i64 {
    // Runs ONCE at startup (0 subprocesses during daemon runtime!)
    Command::new("date")
        .arg("+%z")
        .output()
        .ok()
        .and_then(|o| {
            let s = String::from_utf8_lossy(&o.stdout).trim().to_string();
            if s.len() < 5 { return None; }
            let sign: i64 = if s.starts_with('-') { -1 } else { 1 };
            let hrs: i64 = s[1..3].parse().ok()?;
            let mins: i64 = s[3..5].parse().ok()?;
            Some(sign * (hrs * 3600 + mins * 60))
        })
        .unwrap_or(0)
}

pub fn spawn_notifications_thread(tx: SyncSender<(u8, Vec<u8>)>, tz_offset_secs: i64) {
    thread::spawn(move || loop {
        let child = Command::new("dbus-monitor")
            .args([
                "--session",
                "interface='org.freedesktop.Notifications',member='Notify'",
            ])
            .stdout(Stdio::piped())
            .stderr(Stdio::null())
            .spawn();

        let mut child = match child {
            Ok(c) => c,
            Err(_) => {
                thread::sleep(Duration::from_secs(5));
                continue;
            }
        };

        let Some(stdout) = child.stdout.take() else {
            thread::sleep(Duration::from_secs(3));
            continue;
        };

        let reader = BufReader::new(stdout);
        let mut in_notify = false;
        let mut strings: Vec<String> = Vec::new();

        for line in reader.lines().flatten() {
            let trimmed = line.trim();
            if trimmed.starts_with("method call") && trimmed.contains("member=Notify") {
                if in_notify && strings.len() >= 3 {
                    emit_notif(&tx, &strings, tz_offset_secs);
                }
                in_notify = true;
                strings.clear();
                continue;
            }

            if in_notify {
                if trimmed.starts_with("string \"") {
                    let s = trimmed
                        .trim_start_matches("string \"")
                        .trim_end_matches('"')
                        .to_string();
                    strings.push(s);
                    if strings.len() >= 4 {
                        emit_notif(&tx, &strings, tz_offset_secs);
                        in_notify = false;
                        strings.clear();
                    }
                } else if trimmed.starts_with("method ") || trimmed.starts_with("signal ") {
                    if strings.len() >= 3 {
                        emit_notif(&tx, &strings, tz_offset_secs);
                    }
                    in_notify = false;
                    strings.clear();
                }
            }
        }

        let _ = child.kill();
        let _ = child.wait();
        thread::sleep(Duration::from_secs(3));
    });
}

fn emit_notif(tx: &SyncSender<(u8, Vec<u8>)>, strings: &[String], tz_offset_secs: i64) {
    let app = strings.first().cloned().unwrap_or_else(|| "Desktop".into());
    let title = strings.get(2).cloned().unwrap_or_default();
    let body = strings.get(3).cloned().unwrap_or_default();
    if title.is_empty() && body.is_empty() {
        return;
    }

    let payload = NotifPayload {
        id: NEXT_ID.fetch_add(1, Ordering::Relaxed),
        app: truncate_chars(&app, 22),
        title: truncate_chars(&title, 44),
        body: truncate_chars(&body, 98),
        time: fast_local_hhmm(tz_offset_secs),
        urgency: 1,
    };

    if let Ok(json) = serde_json::to_vec(&payload) {
        let _ = tx.try_send((MSG_NOTIF_PUSH, json));
    }
}

fn truncate_chars(s: &str, max_chars: usize) -> String {
    let mut out: String = s.chars().take(max_chars).collect();
    if s.chars().count() > max_chars {
        out.push_str("...");
    }
    out
}
