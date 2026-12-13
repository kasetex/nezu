use serde::{Deserialize, Serialize};
use std::fs;
use std::path::PathBuf;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct TaskPreset {
    pub id: String,
    pub label: String,
    /// Either a shell command ("shell:...") or an AI prompt ("ai:...")
    pub action: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct NezuConfig {
    pub serial_port: Option<String>,
    pub tcp_bind: String,
    pub stt_command: String,
    pub tts_command: String,
    pub claude_cli_bin: String,
    pub codex_cli_bin: String,
    pub antigravity_bin: String,
    pub claude_desktop_hook: String,
    pub tasks: Vec<TaskPreset>,
}

impl Default for NezuConfig {
    fn default() -> Self {
        Self {
            serial_port: None,
            tcp_bind: "0.0.0.0:7842".to_string(),
            stt_command: "whisper-cli -m ~/.local/share/whisper/ggml-base.en.bin -f {wav} --no-timestamps -nt".to_string(),
            tts_command: "espeak-ng -s 165 --stdout \"{text}\"".to_string(),
            claude_cli_bin: "claude".to_string(),
            codex_cli_bin: "codex".to_string(),
            antigravity_bin: "antigravity".to_string(),
            claude_desktop_hook: "notify-send 'Nezu -> Claude Desktop' \"{prompt}\"".to_string(),
            tasks: vec![
                TaskPreset {
                    id: "status".into(),
                    label: "Git Status".into(),
                    action: "shell:git -C ~/Projects/nezu status -sb".into(),
                },
                TaskPreset {
                    id: "tests".into(),
                    label: "Sys Load".into(),
                    action: "shell:uptime -p".into(),
                },
                TaskPreset {
                    id: "summary".into(),
                    label: "AI Check-in".into(),
                    action: "ai:Give me a crisp one-sentence status greeting.".into(),
                },
                TaskPreset {
                    id: "lock".into(),
                    label: "Lock PC".into(),
                    action: "shell:cinnamon-screensaver-command -l".into(),
                },
            ],
        }
    }
}

impl NezuConfig {
    pub fn config_path() -> PathBuf {
        let home = std::env::var("HOME").unwrap_or_else(|_| ".".into());
        PathBuf::from(home).join(".config/nezu/config.json")
    }

    pub fn load_or_create() -> Self {
        let path = Self::config_path();
        if let Ok(text) = fs::read_to_string(&path) {
            if let Ok(cfg) = serde_json::from_str::<NezuConfig>(&text) {
                return cfg;
            }
        }
        let cfg = Self::default();
        if let Some(parent) = path.parent() {
            let _ = fs::create_dir_all(parent);
        }
        if let Ok(text) = serde_json::to_string_pretty(&cfg) {
            let _ = fs::write(&path, text);
        }
        cfg
    }
}

pub fn auto_detect_esp32_port() -> Option<String> {
    if let Ok(entries) = fs::read_dir("/dev/serial/by-id") {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().to_string();
            if name.contains("Espressif") || name.contains("303a") {
                return Some(entry.path().to_string_lossy().to_string());
            }
        }
    }
    for cand in ["/dev/ttyACM1", "/dev/ttyACM0", "/dev/ttyUSB0"] {
        if std::path::Path::new(cand).exists() {
            return Some(cand.to_string());
        }
    }
    None
}
