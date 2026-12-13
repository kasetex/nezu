mod ai;
mod audio;
mod config;
mod notifications;
mod proto;

use serde_json::{json, Value};
use std::fs::OpenOptions;
use std::io::{Read, Write};
use std::net::TcpListener;
use std::os::unix::fs::OpenOptionsExt;
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::mpsc::{self, SyncSender};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::{Duration, Instant};

use crate::ai::{handle_conv_list_req, handle_voice_ctrl, SharedVoice, VoiceSession};
use crate::config::{auto_detect_esp32_port, NezuConfig};
use crate::notifications::{detect_tz_offset_secs, fast_local_hhmm};
use crate::proto::{
    encode_frame, Frame, FrameParser, MSG_CONV_LIST_REQ, MSG_MEDIA_CMD, MSG_NOTIF_ACK,
    MSG_PC_CMD, MSG_PING, MSG_PONG, MSG_VOICE_CTRL, MSG_VOICE_PCM_UP,
};

struct Args {
    port: Option<String>,
    tcp: Option<String>,
}

impl Args {
    fn parse() -> Self {
        let mut port = None;
        let mut tcp = None;
        let mut it = std::env::args().skip(1);
        while let Some(arg) = it.next() {
            match arg.as_str() {
                "-p" | "--port" => port = it.next(),
                "--tcp" => tcp = it.next(),
                "-h" | "--help" => {
                    println!("Usage: nezu-daemon [--port /dev/ttyACM1] [--tcp 0.0.0.0:7842]");
                    std::process::exit(0);
                }
                _ => {}
            }
        }
        Self { port, tcp }
    }
}

type SinkList = Arc<Mutex<Vec<SyncSender<Vec<u8>>>>>;

fn write_all_nonblock(port: &mut std::fs::File, mut data: &[u8]) -> std::io::Result<()> {
    let deadline = Instant::now() + Duration::from_millis(600);
    while !data.is_empty() {
        match port.write(data) {
            Ok(0) => {
                return Err(std::io::Error::new(
                    std::io::ErrorKind::WriteZero,
                    "serial write zero",
                ))
            }
            Ok(n) => data = &data[n..],
            Err(e)
                if e.kind() == std::io::ErrorKind::WouldBlock
                    || e.kind() == std::io::ErrorKind::Interrupted =>
            {
                if Instant::now() >= deadline {
                    return Ok(());
                }
                thread::sleep(Duration::from_millis(1));
            }
            Err(e) => return Err(e),
        }
    }
    Ok(())
}

fn main() {
    let args = Args::parse();
    let cfg = NezuConfig::load_or_create();
    let tz_offset = detect_tz_offset_secs();
    println!(
        "[nezu] v2 daemon ready (config: {}, display: {})",
        NezuConfig::config_path().display(),
        cfg.display_env
    );

    let (out_tx, out_rx) = mpsc::sync_channel::<(u8, Vec<u8>)>(256);
    let (in_tx, in_rx) = mpsc::sync_channel::<Frame>(256);
    let sinks: SinkList = Arc::new(Mutex::new(Vec::new()));
    let link_gen = Arc::new(AtomicU64::new(0));

    // Frame encoder & fan-out to all active links (USB-C + Wi-Fi TCP)
    {
        let sinks = sinks.clone();
        thread::spawn(move || {
            let mut seq: u8 = 0;
            while let Ok((msg_type, payload)) = out_rx.recv() {
                let wire = encode_frame(msg_type, seq, &payload);
                seq = seq.wrapping_add(1);
                if let Ok(mut list) = sinks.lock() {
                    list.retain(|s| match s.try_send(wire.clone()) {
                        Err(mpsc::TrySendError::Disconnected(_)) => false,
                        _ => true,
                    });
                }
            }
        });
    }

    // Spawn high-speed host producers
    audio::spawn_spectrum_thread(out_tx.clone());
    audio::spawn_media_meta_thread(out_tx.clone(), link_gen.clone());
    notifications::spawn_notifications_thread(out_tx.clone(), tz_offset);

    // Zero-subprocess clock heartbeat + cached date string (2s)
    {
        let tx = out_tx.clone();
        let date_str = std::process::Command::new("date")
            .arg("+%A, %B %-d")
            .output()
            .ok()
            .map(|o| String::from_utf8_lossy(&o.stdout).trim().to_string())
            .filter(|s| !s.is_empty())
            .unwrap_or_else(|| "Connected".into());
        thread::spawn(move || loop {
            let ping = json!({
                "time": fast_local_hhmm(tz_offset),
                "date": date_str,
            });
            let _ = tx.try_send((MSG_PING, ping.to_string().into_bytes()));
            thread::sleep(Duration::from_secs(2));
        });
    }

    // USB-C Primary Transport Thread (low-latency 2ms poll)
    {
        let port_override = args.port.clone().or_else(|| cfg.serial_port.clone());
        let sinks = sinks.clone();
        let in_tx = in_tx.clone();
        let link_gen = link_gen.clone();
        thread::spawn(move || loop {
            let Some(port_path) = port_override.clone().or_else(auto_detect_esp32_port) else {
                thread::sleep(Duration::from_secs(2));
                continue;
            };

            let _ = std::process::Command::new("stty")
                .args(["-F", &port_path, "115200", "raw", "-echo", "-echoe", "-echok", "-hupcl", "min", "0", "time", "0"])
                .status();

            let Ok(mut port) = OpenOptions::new()
                .read(true)
                .write(true)
                .custom_flags(0x800) // O_NONBLOCK
                .open(&port_path)
            else {
                thread::sleep(Duration::from_secs(2));
                continue;
            };
            println!("[nezu] USB-C linked on {}", port_path);

            let (tx_wire, rx_wire) = mpsc::sync_channel::<Vec<u8>>(256);
            if let Ok(mut list) = sinks.lock() {
                list.push(tx_wire);
            }
            link_gen.fetch_add(1, Ordering::Relaxed);

            let mut parser = FrameParser::new();
            let mut buf = [0u8; 2048];

            loop {
                let mut err_hit = false;
                while let Ok(wire) = rx_wire.try_recv() {
                    if let Err(_) = write_all_nonblock(&mut port, &wire) {
                        err_hit = true;
                        break;
                    }
                }
                if err_hit {
                    println!("[nezu] USB-C write error, reconnecting...");
                    break;
                }

                match port.read(&mut buf) {
                    Ok(n) if n > 0 => {
                        for frame in parser.feed(&buf[..n]) {
                            let _ = in_tx.try_send(frame);
                        }
                    }
                    Ok(_) => thread::sleep(Duration::from_millis(2)),
                    Err(e)
                        if e.kind() == std::io::ErrorKind::WouldBlock
                            || e.kind() == std::io::ErrorKind::TimedOut =>
                    {
                        thread::sleep(Duration::from_millis(2));
                    }
                    Err(_) => {
                        println!("[nezu] USB-C disconnected, retrying...");
                        break;
                    }
                }
            }
            thread::sleep(Duration::from_secs(1));
        });
    }

    // Wi-Fi TCP Fallback Listener Thread
    {
        let bind_addr = args.tcp.clone().unwrap_or_else(|| cfg.tcp_bind.clone());
        let sinks = sinks.clone();
        let in_tx = in_tx.clone();
        let link_gen = link_gen.clone();
        thread::spawn(move || {
            let Ok(listener) = TcpListener::bind(&bind_addr) else {
                eprintln!("[nezu] TCP bind failed on {}", bind_addr);
                return;
            };
            println!("[nezu] Wi-Fi TCP listener ready on {}", bind_addr);
            for stream in listener.incoming().flatten() {
                let addr = stream.peer_addr().ok();
                println!("[nezu] Wi-Fi client connected: {:?}", addr);
                let _ = stream.set_nodelay(true);
                let Ok(mut rd) = stream.try_clone() else { continue };
                let mut wr = stream;

                let (tx_wire, rx_wire) = mpsc::sync_channel::<Vec<u8>>(256);
                if let Ok(mut list) = sinks.lock() {
                    list.push(tx_wire);
                }
                link_gen.fetch_add(1, Ordering::Relaxed);

                thread::spawn(move || {
                    while let Ok(wire) = rx_wire.recv() {
                        if wr.write_all(&wire).is_err() {
                            break;
                        }
                    }
                });

                let in_tx = in_tx.clone();
                thread::spawn(move || {
                    let mut parser = FrameParser::new();
                    let mut buf = [0u8; 2048];
                    while let Ok(n) = rd.read(&mut buf) {
                        if n == 0 {
                            break;
                        }
                        for frame in parser.feed(&buf[..n]) {
                            let _ = in_tx.try_send(frame);
                        }
                    }
                    println!("[nezu] Wi-Fi client disconnected: {:?}", addr);
                });
            }
        });
    }

    // Inbound Device -> Host Dispatcher
    let voice: SharedVoice = Arc::new(Mutex::new(VoiceSession::new()));
    while let Ok(frame) = in_rx.recv() {
        match frame.msg_type {
            MSG_VOICE_PCM_UP => {
                // Up to 2 minutes (120s) of 16kHz 16-bit mono PCM for long voice prompts!
                if let Ok(mut v) = voice.lock() {
                    if v.active && v.pcm_bytes.len() < 16000 * 2 * 120 {
                        v.pcm_bytes.extend_from_slice(&frame.payload);
                    }
                }
            }
            MSG_PONG => {}
            MSG_MEDIA_CMD => {
                if let Ok(v) = serde_json::from_slice::<Value>(&frame.payload) {
                    let cmd = v["cmd"].as_str().unwrap_or("").to_string();
                    let val = v["val"].as_i64().unwrap_or(0) as i32;
                    thread::spawn(move || audio::handle_media_cmd(&cmd, val));
                }
            }
            MSG_PC_CMD => {
                if let Ok(v) = serde_json::from_slice::<Value>(&frame.payload) {
                    let cmd = v["cmd"].as_str().unwrap_or("").to_string();
                    let disp = cfg.display_env.clone();
                    println!("[nezu] PC command: {}", cmd);
                    thread::spawn(move || audio::handle_pc_cmd(&cmd, &disp));
                }
            }
            MSG_NOTIF_ACK => {}
            MSG_VOICE_CTRL => {
                if let Ok(v) = serde_json::from_slice::<Value>(&frame.payload) {
                    let cmd = v["cmd"].as_str().unwrap_or("");
                    let asst = v["assistant"].as_str().unwrap_or("claude");
                    let conv_id = v["conv_id"].as_str().unwrap_or("");
                    let vmode = v["voice_mode"].as_bool().unwrap_or(true);
                    handle_voice_ctrl(cmd, asst, conv_id, vmode, voice.clone(), cfg.clone(), out_tx.clone());
                }
            }
            MSG_CONV_LIST_REQ => {
                if let Ok(v) = serde_json::from_slice::<Value>(&frame.payload) {
                    let prov = v["provider"].as_str().unwrap_or("claude");
                    handle_conv_list_req(prov, out_tx.clone());
                }
            }
            _ => {}
        }
    }
}
