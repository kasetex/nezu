pub const MAGIC_0: u8 = 0xAA;
pub const MAGIC_1: u8 = 0x55;
pub const MAX_PAYLOAD: usize = 4096;

/* Host -> Device */
pub const MSG_PING: u8 = 0x01;
pub const MSG_AUDIO_META: u8 = 0x10;
pub const MSG_AUDIO_SPECTRUM: u8 = 0x11;
pub const MSG_ART_CHUNK: u8 = 0x12;
pub const MSG_ART_CLEAR: u8 = 0x13;
pub const MSG_NOTIF_PUSH: u8 = 0x20;
#[allow(dead_code)]
pub const MSG_NOTIF_DISMISS: u8 = 0x21;
#[allow(dead_code)]
pub const MSG_AI_STATE: u8 = 0x30;
pub const MSG_VOICE_PCM_DOWN: u8 = 0x31;
pub const MSG_CONV_LIST_RESP: u8 = 0x33;
pub const MSG_AI_STREAM: u8 = 0x34;

/* Device -> Host */
pub const MSG_PONG: u8 = 0x81;
pub const MSG_MEDIA_CMD: u8 = 0x90;
pub const MSG_PC_CMD: u8 = 0x91;
pub const MSG_NOTIF_ACK: u8 = 0xA0;
pub const MSG_VOICE_CTRL: u8 = 0xB0;
pub const MSG_VOICE_PCM_UP: u8 = 0xB1;
pub const MSG_CONV_LIST_REQ: u8 = 0xB3;

/* 256-entry CRC-16/CCITT-FALSE lookup table (8x faster than bitwise loop) */
const CRC_LUT: [u16; 256] = {
    let mut table = [0u16; 256];
    let mut i = 0;
    while i < 256 {
        let mut crc = (i as u16) << 8;
        let mut j = 0;
        while j < 8 {
            if (crc & 0x8000) != 0 {
                crc = (crc << 1) ^ 0x1021;
            } else {
                crc <<= 1;
            }
            j += 1;
        }
        table[i] = crc;
        i += 1;
    }
    table
};

#[derive(Debug, Clone)]
pub struct Frame {
    pub msg_type: u8,
    #[allow(dead_code)]
    pub seq: u8,
    pub payload: Vec<u8>,
}

#[inline]
fn crc_step(crc: u16, b: u8) -> u16 {
    (crc << 8) ^ CRC_LUT[((crc >> 8) as u8 ^ b) as usize]
}

pub fn crc16_ccitt(data: &[u8]) -> u16 {
    let mut crc: u16 = 0xFFFF;
    for &b in data {
        crc = crc_step(crc, b);
    }
    crc
}

pub fn encode_frame(msg_type: u8, seq: u8, payload: &[u8]) -> Vec<u8> {
    let len = payload.len().min(MAX_PAYLOAD);
    let mut out = Vec::with_capacity(8 + len);
    out.push(MAGIC_0);
    out.push(MAGIC_1);
    out.push(msg_type);
    out.push(seq);
    out.push((len & 0xFF) as u8);
    out.push((len >> 8) as u8);
    out.extend_from_slice(&payload[..len]);
    let crc = crc16_ccitt(&out[2..]);
    out.push((crc & 0xFF) as u8);
    out.push((crc >> 8) as u8);
    out
}

enum State {
    Magic0,
    Magic1,
    Type,
    Seq,
    LenLo,
    LenHi,
    Payload,
    CrcLo,
    CrcHi,
}

pub struct FrameParser {
    state: State,
    msg_type: u8,
    seq: u8,
    expected_len: usize,
    running_crc: u16,
    buf: Vec<u8>,
    crc_lo: u8,
}

impl FrameParser {
    pub fn new() -> Self {
        Self {
            state: State::Magic0,
            msg_type: 0,
            seq: 0,
            expected_len: 0,
            running_crc: 0xFFFF,
            buf: Vec::with_capacity(MAX_PAYLOAD),
            crc_lo: 0,
        }
    }

    pub fn feed(&mut self, bytes: &[u8]) -> Vec<Frame> {
        let mut frames = Vec::new();
        for &b in bytes {
            match self.state {
                State::Magic0 => {
                    if b == MAGIC_0 {
                        self.state = State::Magic1;
                    }
                }
                State::Magic1 => {
                    if b == MAGIC_1 {
                        self.state = State::Type;
                    } else if b != MAGIC_0 {
                        self.state = State::Magic0;
                    }
                }
                State::Type => {
                    self.msg_type = b;
                    self.running_crc = crc_step(0xFFFF, b);
                    self.state = State::Seq;
                }
                State::Seq => {
                    self.seq = b;
                    self.running_crc = crc_step(self.running_crc, b);
                    self.state = State::LenLo;
                }
                State::LenLo => {
                    self.expected_len = b as usize;
                    self.running_crc = crc_step(self.running_crc, b);
                    self.state = State::LenHi;
                }
                State::LenHi => {
                    self.expected_len |= (b as usize) << 8;
                    self.running_crc = crc_step(self.running_crc, b);
                    self.buf.clear();
                    if self.expected_len > MAX_PAYLOAD {
                        self.state = State::Magic0;
                    } else if self.expected_len == 0 {
                        self.state = State::CrcLo;
                    } else {
                        self.state = State::Payload;
                    }
                }
                State::Payload => {
                    self.buf.push(b);
                    self.running_crc = crc_step(self.running_crc, b);
                    if self.buf.len() >= self.expected_len {
                        self.state = State::CrcLo;
                    }
                }
                State::CrcLo => {
                    self.crc_lo = b;
                    self.state = State::CrcHi;
                }
                State::CrcHi => {
                    let rx_crc = (self.crc_lo as u16) | ((b as u16) << 8);
                    if self.running_crc == rx_crc {
                        frames.push(Frame {
                            msg_type: self.msg_type,
                            seq: self.seq,
                            payload: self.buf.clone(),
                        });
                    }
                    self.state = State::Magic0;
                }
            }
        }
        frames
    }
}
