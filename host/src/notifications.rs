use serde::Serialize;
use std::io::{BufRead, BufReader};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicU32, Ordering};
use std::sync::mpsc::SyncSender;
use std::thread;
use std::time::Duration;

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

fn local_hhmm() -> String {
    Command::new("date")
        .arg("+%H:%M")
        .output()
        .ok()
        .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
        .filter(|s| !s.is_empty())
        .unwrap_or_else(|| "--:--".into())
}

pub fn spawn_notifications_thread(tx: SyncSender<(u8, Vec<u8>)>) {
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
                    emit_notif(&tx, &strings);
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
                        emit_notif(&tx, &strings);
                        in_notify = false;
                        strings.clear();
                    }
                } else if trimmed.starts_with("method ") || trimmed.starts_with("signal ") {
                    if strings.len() >= 3 {
                        emit_notif(&tx, &strings);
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

fn emit_notif(tx: &SyncSender<(u8, Vec<u8>)>, strings: &[String]) {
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
        body: truncate_chars(&body, 90),
        time: local_hhmm(),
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
