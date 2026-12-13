use serde::Serialize;
use serde_json::Value;
use std::fs::{self, File};
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::mpsc::SyncSender;
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, SystemTime};

use crate::config::NezuConfig;
use crate::proto::{MSG_AI_STREAM, MSG_CONV_LIST_RESP, MSG_VOICE_PCM_DOWN};

#[derive(Debug, Serialize)]
struct AiStreamMsg {
    assistant: String,
    state: String,
    append: bool,
    text: String,
}

#[derive(Debug, Clone, Serialize)]
pub struct ConvEntry {
    pub id: String,
    pub title: String,
    pub age: String,
}

#[derive(Debug, Serialize)]
struct ConvListResp {
    provider: String,
    convs: Vec<ConvEntry>,
}

pub struct VoiceSession {
    pub active: bool,
    pub assistant: String,
    pub conv_id: String,
    pub voice_mode: bool,
    pub pcm_bytes: Vec<u8>,
}

impl VoiceSession {
    pub fn new() -> Self {
        Self {
            active: false,
            assistant: "claude".into(),
            conv_id: String::new(),
            voice_mode: true,
            pcm_bytes: Vec::with_capacity(16000 * 2 * 30),
        }
    }
}

pub type SharedVoice = Arc<Mutex<VoiceSession>>;

/// Stream arbitrarily long text to the ESP32 in 1024-byte chunks (zero 240-char truncation!)
fn send_ai_stream(
    tx: &SyncSender<(u8, Vec<u8>)>,
    assistant: &str,
    state: &str,
    append: bool,
    text: &str,
) {
    if text.is_empty() {
        let msg = AiStreamMsg {
            assistant: assistant.into(),
            state: state.into(),
            append,
            text: String::new(),
        };
        if let Ok(j) = serde_json::to_vec(&msg) {
            let _ = tx.send((MSG_AI_STREAM, j));
        }
        return;
    }

    let chars: Vec<char> = text.chars().collect();
    let mut first = true;
    for chunk in chars.chunks(900) {
        let s: String = chunk.iter().collect();
        let msg = AiStreamMsg {
            assistant: assistant.into(),
            state: state.into(),
            append: if first { append } else { true },
            text: s,
        };
        first = false;
        if let Ok(j) = serde_json::to_vec(&msg) {
            let _ = tx.send((MSG_AI_STREAM, j));
        }
        thread::sleep(Duration::from_millis(8));
    }
}

pub fn handle_conv_list_req(provider: &str, tx: SyncSender<(u8, Vec<u8>)>) {
    let prov = provider.to_string();
    thread::spawn(move || {
        let mut convs = vec![ConvEntry {
            id: String::new(),
            title: "+ New Conversation".into(),
            age: String::new(),
        }];

        let discovered = match prov.as_str() {
            "claude" => discover_claude_convs(),
            "codex" => discover_codex_convs(),
            "antigravity" => discover_antigravity_convs(),
            _ => Vec::new(),
        };
        convs.extend(discovered.into_iter().take(7));

        let resp = ConvListResp {
            provider: prov,
            convs,
        };
        if let Ok(json) = serde_json::to_vec(&resp) {
            let _ = tx.send((MSG_CONV_LIST_RESP, json));
        }
    });
}

fn format_age(modified: SystemTime) -> String {
    let secs = SystemTime::now()
        .duration_since(modified)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    if secs < 60 {
        "now".into()
    } else if secs < 3600 {
        format!("{}m", secs / 60)
    } else if secs < 86400 {
        format!("{}h", secs / 3600)
    } else {
        format!("{}d", secs / 86400)
    }
}

/// Discover real Claude Code sessions from ~/.claude/projects/*/*.jsonl
fn discover_claude_convs() -> Vec<ConvEntry> {
    let home = std::env::var("HOME").unwrap_or_else(|_| "/home/kasey".into());
    let root = PathBuf::from(home).join(".claude/projects");
    let mut found: Vec<(SystemTime, ConvEntry)> = Vec::new();

    let Ok(proj_dirs) = fs::read_dir(&root) else { return Vec::new() };
    for proj in proj_dirs.flatten() {
        let ppath = proj.path();
        if !ppath.is_dir() { continue; }
        let proj_slug = proj.file_name().to_string_lossy().to_string();
        let short_proj = proj_slug.rsplit('-').next().unwrap_or(&proj_slug).to_string();

        let Ok(files) = fs::read_dir(&ppath) else { continue };
        for f in files.flatten() {
            let fp = f.path();
            if fp.extension().and_then(|e| e.to_str()) != Some("jsonl") { continue; }
            let Some(stem) = fp.file_stem().and_then(|s| s.to_str()) else { continue };
            if stem.len() < 16 { continue; } // UUID check
            let Ok(meta) = f.metadata() else { continue };
            let mtime = meta.modified().unwrap_or(SystemTime::UNIX_EPOCH);

            let snippet = extract_claude_first_prompt(&fp)
                .unwrap_or_else(|| short_proj.clone());
            let title = truncate_chars(&format!("{}: {}", short_proj, snippet), 56);
            found.push((mtime, ConvEntry {
                id: stem.to_string(),
                title,
                age: format_age(mtime),
            }));
        }
    }

    found.sort_by(|a, b| b.0.cmp(&a.0));
    found.into_iter().take(7).map(|(_, e)| e).collect()
}

fn extract_claude_first_prompt(path: &Path) -> Option<String> {
    let file = File::open(path).ok()?;
    let reader = BufReader::new(file);
    for line in reader.lines().take(25).flatten() {
        let Ok(v) = serde_json::from_str::<Value>(&line) else { continue };
        if v["type"].as_str() == Some("user") {
            if let Some(content) = v["message"]["content"].as_str() {
                let clean = content.replace('\n', " ").trim().to_string();
                if !clean.is_empty() && !clean.starts_with('<') {
                    return Some(clean);
                }
            }
        }
    }
    None
}

/// Discover real Codex sessions from ~/.codex/sessions/YYYY/MM/DD/rollout-*-<uuid>.jsonl*
fn discover_codex_convs() -> Vec<ConvEntry> {
    let home = std::env::var("HOME").unwrap_or_else(|_| "/home/kasey".into());
    let root = PathBuf::from(home).join(".codex/sessions");
    let mut found: Vec<(SystemTime, ConvEntry)> = Vec::new();
    walk_codex_dir(&root, &mut found, 0);
    found.sort_by(|a, b| b.0.cmp(&a.0));
    found.into_iter().take(7).map(|(_, e)| e).collect()
}

fn walk_codex_dir(dir: &Path, out: &mut Vec<(SystemTime, ConvEntry)>, depth: usize) {
    if depth > 4 { return; }
    let Ok(entries) = fs::read_dir(dir) else { return };
    for entry in entries.flatten() {
        let p = entry.path();
        if p.is_dir() {
            walk_codex_dir(&p, out, depth + 1);
            continue;
        }
        let fname = entry.file_name().to_string_lossy().to_string();
        if !fname.starts_with("rollout-") { continue; }
        let base = fname
            .trim_end_matches(".zst")
            .trim_end_matches(".jsonl");
        // Extract trailing UUID (36 chars: 8-4-4-4-12)
        if base.len() < 36 { continue; }
        let uuid = &base[base.len() - 36..];
        let date_part = base
            .trim_start_matches("rollout-")
            .chars()
            .take(16)
            .collect::<String>()
            .replace('T', " ");
        let mtime = entry
            .metadata()
            .and_then(|m| m.modified())
            .unwrap_or(SystemTime::UNIX_EPOCH);
        out.push((mtime, ConvEntry {
            id: uuid.to_string(),
            title: format!("Codex {}", date_part),
            age: format_age(mtime),
        }));
    }
}

/// Discover real Antigravity conversations (live ConversationService API or brain/ fallback)
fn discover_antigravity_convs() -> Vec<ConvEntry> {
    if let (Ok(addr), Ok(csrf)) = (
        std::env::var("ANTIGRAVITY_LS_ADDRESS"),
        std::env::var("ANTIGRAVITY_CSRF_TOKEN"),
    ) {
        let url = format!("http://{}/product.v1.ConversationService/ListConversations", addr);
        if let Ok(o) = Command::new("curl")
            .args([
                "-sS", "-m", "2", "-X", "POST", &url,
                "-H", "Content-Type: application/json",
                "-H", "Connect-Protocol-Version: 1",
                "-H", &format!("x-antigravity-csrf-token: {}", csrf),
                "-d", "{\"pageSize\":8,\"includeArchived\":false}",
            ])
            .output()
        {
            if let Ok(v) = serde_json::from_slice::<Value>(&o.stdout) {
                if let Some(arr) = v["conversations"].as_array() {
                    let mut list = Vec::new();
                    for c in arr {
                        let id = c["id"].as_str().unwrap_or("").to_string();
                        if id.is_empty() { continue; }
                        let title_owned = truncate_chars(
                            c["annotations"]["title"]
                                .as_str()
                                .filter(|s| !s.is_empty())
                                .or_else(|| c["state"]["summary"].as_str())
                                .unwrap_or(&id[..8.min(id.len())]),
                            54,
                        );
                        list.push(ConvEntry {
                            id,
                            title: title_owned,
                            age: "live".into(),
                        });
                    }
                    if !list.is_empty() {
                        return list;
                    }
                }
            }
        }
    }

    // Fallback: scan ~/.gemini/antigravity/brain/<uuid>
    let home = std::env::var("HOME").unwrap_or_else(|_| "/home/kasey".into());
    let root = PathBuf::from(home).join(".gemini/antigravity/brain");
    let mut found: Vec<(SystemTime, ConvEntry)> = Vec::new();
    if let Ok(entries) = fs::read_dir(&root) {
        for e in entries.flatten() {
            let p = e.path();
            if !p.is_dir() { continue; }
            let id = e.file_name().to_string_lossy().to_string();
            if id.len() < 32 || !id.contains('-') { continue; }
            let mtime = e.metadata().and_then(|m| m.modified()).unwrap_or(SystemTime::UNIX_EPOCH);
            found.push((mtime, ConvEntry {
                id: id.clone(),
                title: format!("AGY {}", &id[..8]),
                age: format_age(mtime),
            }));
        }
    }
    found.sort_by(|a, b| b.0.cmp(&a.0));
    found.into_iter().take(7).map(|(_, e)| e).collect()
}

pub fn handle_voice_ctrl(
    cmd: &str,
    assistant: &str,
    conv_id: &str,
    voice_mode: bool,
    voice: SharedVoice,
    cfg: NezuConfig,
    tx: SyncSender<(u8, Vec<u8>)>,
) {
    match cmd {
        "start" => {
            if let Ok(mut v) = voice.lock() {
                v.active = true;
                v.assistant = assistant.to_string();
                v.conv_id = conv_id.to_string();
                v.voice_mode = voice_mode;
                v.pcm_bytes.clear();
            }
            send_ai_stream(&tx, assistant, "listening", false, "Listening on dual-mic array...\nSpeak your full prompt, then tap Send.");
        }
        "cancel" => {
            if let Ok(mut v) = voice.lock() {
                v.active = false;
                v.pcm_bytes.clear();
            }
            send_ai_stream(&tx, assistant, "idle", false, "Cancelled.");
        }
        "stop" => {
            let (pcm, asst, cid, vmode) = {
                let Ok(mut v) = voice.lock() else { return };
                v.active = false;
                let data = std::mem::take(&mut v.pcm_bytes);
                let a = if assistant.is_empty() { v.assistant.clone() } else { assistant.to_string() };
                let c = if conv_id.is_empty() { v.conv_id.clone() } else { conv_id.to_string() };
                (data, a, c, voice_mode)
            };

            if pcm.len() < 3200 {
                send_ai_stream(&tx, &asst, "idle", false, "Audio too short — tap Speak, talk, then tap Send.");
                return;
            }

            thread::spawn(move || {
                let wav_path = "/tmp/nezu-voice.wav";
                if write_wav_16k_mono(Path::new(wav_path), &pcm).is_err() {
                    send_ai_stream(&tx, &asst, "error", false, "Failed to write WAV buffer.");
                    return;
                }

                send_ai_stream(&tx, &asst, "thinking", false, "Transcribing voice prompt locally...");
                let transcript = run_stt(&cfg.stt_command, wav_path);
                if transcript.is_empty() {
                    send_ai_stream(
                        &tx,
                        &asst,
                        "error",
                        false,
                        "No speech transcribed. Speak closer to the dual mics or check stt_command in ~/.config/nezu/config.json.",
                    );
                    return;
                }

                // Stream full user prompt onto the scrollable Liquid Glass reader!
                let prompt_hdr = format!("YOU:\n{}\n\n{}:\n", transcript, asst.to_uppercase());
                send_ai_stream(&tx, &asst, "thinking", false, &prompt_hdr);

                // Dispatch to chosen provider (new or resumed conversation) and stream full reply!
                let reply = dispatch_provider(&cfg, &asst, &cid, &transcript);
                send_ai_stream(&tx, &asst, if vmode { "speaking" } else { "idle" }, true, &reply);

                if vmode {
                    stream_tts_to_device(&cfg.tts_command, &reply, &tx);
                    send_ai_stream(&tx, &asst, "idle", true, "");
                }
            });
        }
        _ => {}
    }
}

fn run_stt(template: &str, wav_path: &str) -> String {
    let cmd = template.replace("{wav}", wav_path);
    match Command::new("bash").args(["-lc", &cmd]).output() {
        Ok(o) if o.status.success() => String::from_utf8_lossy(&o.stdout).trim().to_string(),
        _ => String::new(),
    }
}

fn dispatch_provider(cfg: &NezuConfig, provider: &str, conv_id: &str, prompt: &str) -> String {
    match provider {
        "claude" => {
            let mut cmd = Command::new(&cfg.claude_cli_bin);
            if !conv_id.is_empty() {
                cmd.args(["--resume", conv_id]);
            }
            cmd.args(["-p", prompt, "--output-format", "text"]);
            match cmd.output() {
                Ok(o) if o.status.success() => String::from_utf8_lossy(&o.stdout).trim().to_string(),
                Ok(o) => format!("Claude error: {}", String::from_utf8_lossy(&o.stderr).trim()),
                Err(e) => format!("Claude CLI error: {}", e),
            }
        }
        "codex" => {
            let mut cmd = Command::new(&cfg.codex_cli_bin);
            if !conv_id.is_empty() {
                cmd.args(["exec", "resume", conv_id, prompt]);
            } else {
                cmd.args(["exec", prompt]);
            }
            match cmd.output() {
                Ok(o) if o.status.success() => String::from_utf8_lossy(&o.stdout).trim().to_string(),
                Ok(o) => format!("Codex error: {}", String::from_utf8_lossy(&o.stderr).trim()),
                Err(e) => format!("Codex CLI error: {}", e),
            }
        }
        "antigravity" => {
            if let (Ok(addr), Ok(csrf)) = (
                std::env::var("ANTIGRAVITY_LS_ADDRESS"),
                std::env::var("ANTIGRAVITY_CSRF_TOKEN"),
            ) {
                let url = format!("http://{}/product.v1.ConversationService/CreateConversation", addr);
                let body = serde_json::json!({
                    "title": truncate_chars(prompt, 48),
                    "prompt": [{"text": prompt}],
                });
                if let Ok(o) = Command::new("curl")
                    .args([
                        "-sS", "-m", "10", "-X", "POST", &url,
                        "-H", "Content-Type: application/json",
                        "-H", "Connect-Protocol-Version: 1",
                        "-H", &format!("x-antigravity-csrf-token: {}", csrf),
                        "-d", &body.to_string(),
                    ])
                    .output()
                {
                    if o.status.success() {
                        return format!("Sent prompt to Antigravity!\n\n{}", prompt);
                    }
                }
            }
            match Command::new(&cfg.antigravity_bin)
                .args(["--prompt", prompt])
                .output()
            {
                Ok(o) if o.status.success() => {
                    let s = String::from_utf8_lossy(&o.stdout).trim().to_string();
                    if s.is_empty() { "Dispatched to Antigravity.".into() } else { s }
                }
                Ok(o) => format!("Antigravity error: {}", String::from_utf8_lossy(&o.stderr).trim()),
                Err(e) => format!("Antigravity CLI error: {}", e),
            }
        }
        _ => format!("Unknown provider '{}'", provider),
    }
}

fn stream_tts_to_device(template: &str, text: &str, tx: &SyncSender<(u8, Vec<u8>)>) {
    if template.trim().is_empty() || text.trim().is_empty() {
        return;
    }
    let safe: String = text
        .chars()
        .take(500)
        .map(|c| if c == '"' || c == '$' || c == '`' || c == '\n' { ' ' } else { c })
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

fn truncate_chars(s: &str, max_chars: usize) -> String {
    let mut out: String = s.chars().take(max_chars).collect();
    if s.chars().count() > max_chars {
        out.push_str("...");
    }
    out
}
