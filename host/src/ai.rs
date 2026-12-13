use serde::Serialize;
use std::fs::File;
use std::io::Write;
use std::path::Path;
use std::process::Command;
use std::sync::mpsc::SyncSender;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use crate::config::NezuConfig;
use crate::proto::{MSG_AI_STATE, MSG_VOICE_PCM_DOWN};

#[derive(Debug, Serialize)]
struct AiStateMsg {
    assistant: String,
    state: String,
    transcript: String,
    reply: String,
}

pub struct VoiceSession {
    pub active: bool,
    pub assistant: String,
    pub pcm_bytes: Vec<u8>,
}

impl VoiceSession {
    pub fn new() -> Self {
        Self {
            active: false,
            assistant: "claude".into(),
            pcm_bytes: Vec::with_capacity(16000 * 2 * 10),
        }
    }
}

pub type SharedVoice = Arc<Mutex<VoiceSession>>;

fn send_ai_state(
    tx: &SyncSender<(u8, Vec<u8>)>,
    assistant: &str,
    state: &str,
    transcript: &str,
    reply: &str,
) {
    let msg = AiStateMsg {
        assistant: assistant.to_string(),
        state: state.to_string(),
        transcript: transcript.chars().take(120).collect(),
        reply: reply.chars().take(240).collect(),
    };
    if let Ok(json) = serde_json::to_vec(&msg) {
        let _ = tx.try_send((MSG_AI_STATE, json));
    }
}

pub fn handle_voice_ctrl(
    cmd: &str,
    assistant: &str,
    voice: SharedVoice,
    cfg: NezuConfig,
    tx: SyncSender<(u8, Vec<u8>)>,
) {
    match cmd {
        "start" => {
            if let Ok(mut v) = voice.lock() {
                v.active = true;
                v.assistant = assistant.to_string();
                v.pcm_bytes.clear();
            }
            send_ai_state(&tx, assistant, "listening", "", "Listening on dual-mic array...");
        }
        "cancel" => {
            if let Ok(mut v) = voice.lock() {
                v.active = false;
                v.pcm_bytes.clear();
            }
            send_ai_state(&tx, assistant, "idle", "", "Cancelled.");
        }
        "stop" => {
            let (pcm, asst) = {
                let Ok(mut v) = voice.lock() else { return };
                v.active = false;
                let data = std::mem::take(&mut v.pcm_bytes);
                let a = if assistant.is_empty() {
                    v.assistant.clone()
                } else {
                    assistant.to_string()
                };
                (data, a)
            };

            if pcm.len() < 3200 {
                send_ai_state(&tx, &asst, "idle", "", "Too short - tap orb and speak.");
                return;
            }

            thread::spawn(move || {
                let wav_path = "/tmp/nezu-voice.wav";
                if write_wav_16k_mono(Path::new(wav_path), &pcm).is_err() {
                    send_ai_state(&tx, &asst, "error", "", "Failed to save voice buffer.");
                    return;
                }

                send_ai_state(&tx, &asst, "thinking", "", "Transcribing speech...");
                let transcript = run_stt(&cfg.stt_command, wav_path);
                if transcript.is_empty() {
                    send_ai_state(
                        &tx,
                        &asst,
                        "error",
                        "",
                        "No speech transcribed (check stt_command in ~/.config/nezu/config.json).",
                    );
                    return;
                }

                send_ai_state(&tx, &asst, "thinking", &transcript, "");
                let reply = dispatch_assistant(&cfg, &asst, &transcript);
                send_ai_state(&tx, &asst, "speaking", &transcript, &reply);

                stream_tts_to_device(&cfg.tts_command, &reply, &tx);
                send_ai_state(&tx, &asst, "idle", &transcript, &reply);
            });
        }
        _ => {}
    }
}

pub fn handle_task_run(
    task_id: &str,
    assistant: &str,
    cfg: NezuConfig,
    tx: SyncSender<(u8, Vec<u8>)>,
) {
    let Some(preset) = cfg.tasks.iter().find(|t| t.id == task_id).cloned() else {
        send_ai_state(&tx, assistant, "error", "", &format!("Unknown task: {}", task_id));
        return;
    };

    let asst = assistant.to_string();
    thread::spawn(move || {
        send_ai_state(&tx, &asst, "thinking", &preset.label, "");
        let reply = if let Some(shell_cmd) = preset.action.strip_prefix("shell:") {
            run_shell(shell_cmd)
        } else if let Some(prompt) = preset.action.strip_prefix("ai:") {
            dispatch_assistant(&cfg, &asst, prompt)
        } else {
            run_shell(&preset.action)
        };
        send_ai_state(&tx, &asst, "idle", &preset.label, &reply);
    });
}

fn run_shell(cmd: &str) -> String {
    match Command::new("bash").args(["-lc", cmd]).output() {
        Ok(o) => {
            let out = String::from_utf8_lossy(&o.stdout).trim().to_string();
            let err = String::from_utf8_lossy(&o.stderr).trim().to_string();
            if !out.is_empty() {
                out
            } else if !err.is_empty() {
                err
            } else {
                "Done.".to_string()
            }
        }
        Err(e) => format!("Exec error: {}", e),
    }
}

fn run_stt(template: &str, wav_path: &str) -> String {
    let cmd = template.replace("{wav}", wav_path);
    match Command::new("bash").args(["-lc", &cmd]).output() {
        Ok(o) if o.status.success() => String::from_utf8_lossy(&o.stdout).trim().to_string(),
        _ => String::new(),
    }
}

fn dispatch_assistant(cfg: &NezuConfig, assistant: &str, prompt: &str) -> String {
    let concise_prompt = format!(
        "Respond in 1-2 short sentences suitable for a tiny smart display: {}",
        prompt
    );
    match assistant {
        "claude" => match Command::new(&cfg.claude_cli_bin)
            .args(["-p", &concise_prompt, "--output-format", "text"])
            .output()
        {
            Ok(o) if o.status.success() => String::from_utf8_lossy(&o.stdout).trim().to_string(),
            Ok(o) => format!("Claude err: {}", String::from_utf8_lossy(&o.stderr).trim()),
            Err(e) => format!("Claude not found: {}", e),
        },
        "codex" => match Command::new(&cfg.codex_cli_bin)
            .args(["exec", &concise_prompt])
            .output()
        {
            Ok(o) if o.status.success() => String::from_utf8_lossy(&o.stdout).trim().to_string(),
            Ok(o) => format!("Codex err: {}", String::from_utf8_lossy(&o.stderr).trim()),
            Err(e) => format!("Codex not found: {}", e),
        },
        "antigravity" => match Command::new(&cfg.antigravity_bin)
            .args(["--prompt", &concise_prompt])
            .output()
        {
            Ok(o) if o.status.success() => {
                let s = String::from_utf8_lossy(&o.stdout).trim().to_string();
                if s.is_empty() { "Sent to Antigravity.".into() } else { s }
            }
            Ok(o) => format!("AGY err: {}", String::from_utf8_lossy(&o.stderr).trim()),
            Err(e) => format!("Antigravity CLI err: {}", e),
        },
        "desktop" => {
            let safe = prompt.replace('"', "\\\"");
            let cmd = cfg.claude_desktop_hook.replace("{prompt}", &safe);
            let _ = run_shell(&cmd);
            format!("Dispatched to Desktop: {}", prompt)
        }
        _ => format!("Unknown assistant '{}'", assistant),
    }
}

fn stream_tts_to_device(template: &str, text: &str, tx: &SyncSender<(u8, Vec<u8>)>) {
    if template.trim().is_empty() || text.trim().is_empty() {
        return;
    }
    let safe: String = text
        .chars()
        .take(200)
        .map(|c| if c == '"' || c == '$' || c == '`' { ' ' } else { c })
        .collect();
    let cmd = template.replace("{text}", &safe);
    let Ok(out) = Command::new("bash").args(["-lc", &cmd]).output() else {
        return;
    };
    if !out.status.success() || out.stdout.len() <= 44 {
        return;
    }
    let pcm = if out.stdout.starts_with(b"RIFF") {
        &out.stdout[44..]
    } else {
        &out.stdout[..]
    };
    for chunk in pcm.chunks(640) {
        let _ = tx.send((MSG_VOICE_PCM_DOWN, chunk.to_vec()));
        thread::sleep(Duration::from_millis(18));
    }
}

fn write_wav_16k_mono(path: &Path, pcm: &[u8]) -> std::io::Result<()> {
    let mut f = File::create(path)?;
    let data_len = pcm.len() as u32;
    let riff_len = 36 + data_len;
    f.write_all(b"RIFF")?;
    f.write_all(&riff_len.to_le_bytes())?;
    f.write_all(b"WAVE")?;
    f.write_all(b"fmt ")?;
    f.write_all(&16u32.to_le_bytes())?;
    f.write_all(&1u16.to_le_bytes())?;
    f.write_all(&1u16.to_le_bytes())?;
    f.write_all(&16000u32.to_le_bytes())?;
    f.write_all(&32000u32.to_le_bytes())?;
    f.write_all(&2u16.to_le_bytes())?;
    f.write_all(&16u16.to_le_bytes())?;
    f.write_all(b"data")?;
    f.write_all(&data_len.to_le_bytes())?;
    f.write_all(pcm)?;
    Ok(())
}
