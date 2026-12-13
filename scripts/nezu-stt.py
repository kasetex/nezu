#!/home/kasey/.local/share/nezu-stt/bin/python
"""Fast local speech-to-text helper for nezu-daemon using faster-whisper."""
import sys
from faster_whisper import WhisperModel

def main() -> None:
    if len(sys.argv) < 2:
        sys.exit(1)
    wav_path = sys.argv[1]
    model_size = sys.argv[2] if len(sys.argv) > 2 else "base.en"
    model = WhisperModel(model_size, device="cpu", compute_type="int8")
    segments, _ = model.transcribe(wav_path, beam_size=1, vad_filter=True)
    text = " ".join(seg.text.strip() for seg in segments).strip()
    print(text)

if __name__ == "__main__":
    main()
