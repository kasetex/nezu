use serde::{Deserialize, Serialize};
use std::fs;
use std::path::PathBuf;

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct NezuConfig {
    pub serial_port: Option<String>,
    pub tcp_bind: String,
    pub display_env: String,
    pub stt_command: String,
    pub tts_command: String,
    pub claude_cli_bin: String,
    pub codex_cli_bin: String,
    pub antigravity_bin: String,
}

impl Default for NezuConfig {
    fn default() -> Self {
        let home = std::env::var("HOME").unwrap_or_else(|_| "/home/kasey".into());
        Self {
            serial_port: None,
            tcp_bind: "0.0.0.0:7842".to_string(),
            display_env: std::env::var("DISPLAY").unwrap_or_else(|_| ":0".to_string()),
            stt_command: format!("{}/Projects/nezu/scripts/nezu-stt.py {{wav}} base.en", home),
            tts_command: "espeak-ng -s 165 --stdout \"{text}\"".to_string(),
            claude_cli_bin: format!("{}/.local/bin/claude", home),
            codex_cli_bin: format!("{}/.codex/plugins/.plugin-appserver/codex", home),
            antigravity_bin: format!("{}/.local/bin/antigravity", home),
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
