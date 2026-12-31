use std::fs;
use std::path::{Path, PathBuf};

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum VideoCodec {
    Hevc,
    H264,
    Av1,
}

impl VideoCodec {
    pub fn as_str(&self) -> &'static str {
        match self {
            VideoCodec::Hevc => "hevc",
            VideoCodec::H264 => "h264",
            VideoCodec::Av1 => "av1",
        }
    }

    pub fn label(&self) -> &'static str {
        match self {
            VideoCodec::Hevc => "HEVC (H.265 — Recommended for 240 FPS)",
            VideoCodec::H264 => "H.264 (AVC — Max Compatibility)",
            VideoCodec::Av1 => "AV1 (Blackwell 9th-Gen NVENC)",
        }
    }

    pub fn from_str(s: &str) -> Self {
        match s.trim().to_ascii_lowercase().as_str() {
            "h264" | "avc" | "h.264" => VideoCodec::H264,
            "av1" => VideoCodec::Av1,
            _ => VideoCodec::Hevc,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum RateControlMode {
    Vbr,
    Cbr,
    Quality,
}

impl RateControlMode {
    pub fn as_str(&self) -> &'static str {
        match self {
            RateControlMode::Vbr => "vbr",
            RateControlMode::Cbr => "cbr",
            RateControlMode::Quality => "quality",
        }
    }

    pub fn label(&self) -> &'static str {
        match self {
            RateControlMode::Vbr => "Peak-Constrained VBR (Recommended)",
            RateControlMode::Cbr => "Constant Bitrate (CBR)",
            RateControlMode::Quality => "Quality-Driven VBR",
        }
    }

    pub fn from_str(s: &str) -> Self {
        match s.trim().to_ascii_lowercase().as_str() {
            "cbr" => RateControlMode::Cbr,
            "quality" | "cqp" => RateControlMode::Quality,
            _ => RateControlMode::Vbr,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum ResolutionMode {
    Source,
    Custom,
}

impl ResolutionMode {
    pub fn as_str(&self) -> &'static str {
        match self {
            ResolutionMode::Source => "source",
            ResolutionMode::Custom => "custom",
        }
    }

    pub fn from_str(s: &str) -> Self {
        match s.trim().to_ascii_lowercase().as_str() {
            "custom" | "preset" => ResolutionMode::Custom,
            _ => ResolutionMode::Source,
        }
    }
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum AudioTrackMode {
    Single,
    Separate,
    MixedAndSeparate,
}

impl AudioTrackMode {
    pub fn as_str(&self) -> &'static str {
        match self {
            AudioTrackMode::Single => "single",
            AudioTrackMode::Separate => "separate",
            AudioTrackMode::MixedAndSeparate => "mixed_and_separate",
        }
    }

    pub fn label(&self) -> &'static str {
        match self {
            AudioTrackMode::Separate => "Separate Tracks (2 Tracks — System + Mic)",
            AudioTrackMode::MixedAndSeparate => "Mixed + Separate (3 Tracks — Mixed + System + Mic)",
            AudioTrackMode::Single => "Single Mixed Track (1 Track — System + Mic)",
        }
    }

    pub fn from_str(s: &str) -> Self {
        match s.trim().to_ascii_lowercase().as_str() {
            "single" | "mixed" | "combined" => AudioTrackMode::Single,
            "mixed_and_separate" | "all" | "three" | "3" => AudioTrackMode::MixedAndSeparate,
            _ => AudioTrackMode::Separate,
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct AppConfig {
    // Video
    pub resolution_mode: ResolutionMode,
    pub width: u32,
    pub height: u32,
    pub fps: u32,
    pub codec: VideoCodec,
    pub rate_control: RateControlMode,
    pub video_kbps: u32,
    pub quality_vs_speed: u32,
    pub gop_seconds: u32,

    // Replay & Storage
    pub buffer_seconds: u32,
    pub max_buffer_mb: u32,
    pub min_free_disk_gb: u32,
    pub output_dir: String,
    pub filename_prefix: String,

    // Audio
    pub capture_audio: bool,
    pub capture_mic: bool,
    pub mic_device: String,
    pub audio_track_mode: AudioTrackMode,
    pub audio_kbps: u32,
    pub system_volume: u32,
    pub mic_volume: u32,
    pub mic_noise_gate_db: i32,
    pub play_save_chime: bool,

    // Hotkeys
    pub hotkey_save_replay: String,
    pub hotkey_pause: String,
    pub hotkey_record_toggle: String,
    pub hotkey_mic_mute: String,
    pub hotkey_open_settings: String,

    // Zephyrus G16 Tuning
    pub core_optimizer: bool,
    pub mux_auto_recover: bool,
    pub pause_on_battery: bool,
    pub start_with_windows: bool,
    pub allow_sw_fallback: bool,
}

impl Default for AppConfig {
    fn default() -> Self {
        let output_dir = std::env::var("USERPROFILE")
            .map(|p| format!("{}\\Videos\\ZephyrCap", p))
            .unwrap_or_else(|_| "ZephyrCapClips".to_string());

        Self {
            resolution_mode: ResolutionMode::Source,
            width: 2560,
            height: 1600,
            fps: 240,
            codec: VideoCodec::Hevc,
            rate_control: RateControlMode::Vbr,
            video_kbps: 35000,
            quality_vs_speed: 15,
            gop_seconds: 2,

            buffer_seconds: 300,
            max_buffer_mb: 6144,
            min_free_disk_gb: 10,
            output_dir,
            filename_prefix: "ZephyrCap".to_string(),

            capture_audio: true,
            capture_mic: true,
            mic_device: "Microphone Array".to_string(),
            audio_track_mode: AudioTrackMode::Separate,
            audio_kbps: 192,
            system_volume: 100,
            mic_volume: 100,
            mic_noise_gate_db: -80,
            play_save_chime: true,

            hotkey_save_replay: "Alt+F10".to_string(),
            hotkey_pause: "Ctrl+Alt+F9".to_string(),
            hotkey_record_toggle: "Ctrl+Alt+F8".to_string(),
            hotkey_mic_mute: "Ctrl+Alt+M".to_string(),
            hotkey_open_settings: "Ctrl+Alt+Z".to_string(),

            core_optimizer: true,
            mux_auto_recover: true,
            pause_on_battery: false,
            start_with_windows: false,
            allow_sw_fallback: false,
        }
    }
}

impl AppConfig {
    pub fn default_ini_path() -> PathBuf {
        if let Ok(exe) = std::env::current_exe() {
            if let Some(dir) = exe.parent() {
                let beside = dir.join("zephyrcap.ini");
                if beside.exists() || dir.join("ZephyrCap.exe").exists() {
                    return beside;
                }
                // Dev layout fallback: ../../build/Release/zephyrcap.ini
                if let Some(root) = dir.parent().and_then(|p| p.parent()).and_then(|p| p.parent()) {
                    let dev = root.join("build").join("Release").join("zephyrcap.ini");
                    if dev.parent().map(|p| p.exists()).unwrap_or(false) {
                        return dev;
                    }
                }
                return beside;
            }
        }
        PathBuf::from("zephyrcap.ini")
    }

    pub fn active_audio_track_count(&self) -> u32 {
        match (self.capture_audio, self.capture_mic) {
            (false, false) => 0,
            (true, false) | (false, true) => 1,
            (true, true) => match self.audio_track_mode {
                AudioTrackMode::Single => 1,
                AudioTrackMode::Separate => 2,
                AudioTrackMode::MixedAndSeparate => 3,
            },
        }
    }

    pub fn estimated_buffer_mb(&self) -> f64 {
        let tracks = self.active_audio_track_count() as f64;
        let total_kbps = self.video_kbps as f64 + (self.audio_kbps as f64 * tracks);
        (total_kbps * self.buffer_seconds as f64) / 8.0 / 1024.0
    }

    pub fn apply_preset(&mut self, name: &str) {
        match name {
            "source_240_comp" => {
                self.resolution_mode = ResolutionMode::Source;
                self.width = 2560;
                self.height = 1600;
                self.fps = 240;
                self.codec = VideoCodec::Hevc;
                self.video_kbps = 40000;
                self.quality_vs_speed = 15;
                self.buffer_seconds = 300;
                self.max_buffer_mb = 4096;
            }
            "source_240_20m" => {
                self.resolution_mode = ResolutionMode::Source;
                self.width = 2560;
                self.height = 1600;
                self.fps = 240;
                self.codec = VideoCodec::Hevc;
                self.video_kbps = 30000;
                self.quality_vs_speed = 15;
                self.buffer_seconds = 1200;
                self.max_buffer_mb = 6144;
            }
            "2560x1280_240" => {
                self.resolution_mode = ResolutionMode::Custom;
                self.width = 2560;
                self.height = 1280;
                self.fps = 240;
                self.codec = VideoCodec::Hevc;
                self.video_kbps = 35000;
                self.quality_vs_speed = 15;
                self.buffer_seconds = 600;
                self.max_buffer_mb = 4096;
            }
            "1080p_120" => {
                self.resolution_mode = ResolutionMode::Custom;
                self.width = 1920;
                self.height = 1080;
                self.fps = 120;
                self.codec = VideoCodec::H264;
                self.video_kbps = 16000;
                self.quality_vs_speed = 25;
                self.buffer_seconds = 1200;
                self.max_buffer_mb = 3072;
            }
            "eco_720p60" => {
                self.resolution_mode = ResolutionMode::Custom;
                self.width = 1280;
                self.height = 720;
                self.fps = 60;
                self.codec = VideoCodec::Hevc;
                self.video_kbps = 5000;
                self.quality_vs_speed = 20;
                self.buffer_seconds = 300;
                self.max_buffer_mb = 512;
            }
            _ => {}
        }
    }

    pub fn parse_ini(content: &str, mut cfg: Self) -> Self {
        for raw_line in content.lines() {
            let line = raw_line.split([';', '#']).next().unwrap_or("").trim();
            if line.is_empty() || line.starts_with('[') {
                continue;
            }
            let Some((k, v)) = line.split_once('=') else {
                continue;
            };
            let key = k.trim().to_ascii_lowercase();
            let val = v.trim();
            let parse_bool = |s: &str, fb: bool| match s.to_ascii_lowercase().as_str() {
                "1" | "true" | "yes" | "on" => true,
                "0" | "false" | "no" | "off" => false,
                _ => fb,
            };

            match key.as_str() {
                "resolution_mode" => cfg.resolution_mode = ResolutionMode::from_str(val),
                "width" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.width = n.clamp(320, 3840) & !1;
                    }
                }
                "height" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.height = n.clamp(240, 2160) & !1;
                    }
                }
                "fps" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.fps = n.clamp(15, 240);
                    }
                }
                "codec" => cfg.codec = VideoCodec::from_str(val),
                "rate_control" => cfg.rate_control = RateControlMode::from_str(val),
                "video_kbps" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.video_kbps = n.clamp(1000, 150000);
                    }
                }
                "quality_vs_speed" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.quality_vs_speed = n.clamp(0, 100);
                    }
                }
                "gop_seconds" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.gop_seconds = n.clamp(1, 5);
                    }
                }
                "buffer_seconds" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.buffer_seconds = n.clamp(15, 1200);
                    }
                }
                "max_buffer_mb" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.max_buffer_mb = n.clamp(256, 16384);
                    }
                }
                "min_free_disk_gb" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.min_free_disk_gb = n.clamp(1, 100);
                    }
                }
                "output_dir" if !val.is_empty() => cfg.output_dir = val.to_string(),
                "filename_prefix" if !val.is_empty() => cfg.filename_prefix = val.to_string(),
                "capture_audio" => cfg.capture_audio = parse_bool(val, cfg.capture_audio),
                "capture_mic" => cfg.capture_mic = parse_bool(val, cfg.capture_mic),
                "mic_device" => {
                    cfg.mic_device = if val.is_empty() {
                        "default".to_string()
                    } else {
                        val.to_string()
                    };
                }
                "audio_track_mode" => cfg.audio_track_mode = AudioTrackMode::from_str(val),
                "audio_kbps" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.audio_kbps = match n {
                            0..=144 => 128,
                            145..=224 => 192,
                            225..=288 => 256,
                            _ => 320,
                        };
                    }
                }
                "system_volume" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.system_volume = n.clamp(0, 200);
                    }
                }
                "mic_volume" => {
                    if let Ok(n) = val.parse::<u32>() {
                        cfg.mic_volume = n.clamp(0, 200);
                    }
                }
                "mic_noise_gate_db" => {
                    if let Ok(n) = val.parse::<i32>() {
                        cfg.mic_noise_gate_db = n.clamp(-80, -10);
                    }
                }
                "play_save_chime" => cfg.play_save_chime = parse_bool(val, cfg.play_save_chime),
                "hotkey_save_replay" if !val.is_empty() => cfg.hotkey_save_replay = val.to_string(),
                "hotkey_pause" if !val.is_empty() => cfg.hotkey_pause = val.to_string(),
                "hotkey_record_toggle" if !val.is_empty() => cfg.hotkey_record_toggle = val.to_string(),
                "hotkey_mic_mute" if !val.is_empty() => cfg.hotkey_mic_mute = val.to_string(),
                "hotkey_open_settings" if !val.is_empty() => cfg.hotkey_open_settings = val.to_string(),
                "core_optimizer" => cfg.core_optimizer = parse_bool(val, cfg.core_optimizer),
                "mux_auto_recover" => cfg.mux_auto_recover = parse_bool(val, cfg.mux_auto_recover),
                "pause_on_battery" => cfg.pause_on_battery = parse_bool(val, cfg.pause_on_battery),
                "start_with_windows" => cfg.start_with_windows = parse_bool(val, cfg.start_with_windows),
                "allow_sw_fallback" => cfg.allow_sw_fallback = parse_bool(val, cfg.allow_sw_fallback),
                _ => {}
            }
        }
        cfg
    }

    pub fn serialize_ini(&self) -> String {
        format!(
            "; ZephyrCap G16 Configuration (ASUS ROG Zephyrus G16 GU605CR)\n\
             [video]\n\
             resolution_mode={}\n\
             width={}\n\
             height={}\n\
             fps={}\n\
             codec={}\n\
             rate_control={}\n\
             video_kbps={}\n\
             quality_vs_speed={}\n\
             gop_seconds={}\n\
             \n\
             [replay]\n\
             buffer_seconds={}\n\
             max_buffer_mb={}\n\
             min_free_disk_gb={}\n\
             output_dir={}\n\
             filename_prefix={}\n\
             \n\
             [audio]\n\
             capture_audio={}\n\
             capture_mic={}\n\
             mic_device={}\n\
             audio_track_mode={}\n\
             audio_kbps={}\n\
             system_volume={}\n\
             mic_volume={}\n\
             mic_noise_gate_db={}\n\
             play_save_chime={}\n\
             \n\
             [hotkeys]\n\
             hotkey_save_replay={}\n\
             hotkey_pause={}\n\
             hotkey_record_toggle={}\n\
             hotkey_mic_mute={}\n\
             hotkey_open_settings={}\n\
             \n\
             [tuning]\n\
             core_optimizer={}\n\
             mux_auto_recover={}\n\
             pause_on_battery={}\n\
             start_with_windows={}\n\
             allow_sw_fallback={}\n",
            self.resolution_mode.as_str(),
            self.width & !1,
            self.height & !1,
            self.fps,
            self.codec.as_str(),
            self.rate_control.as_str(),
            self.video_kbps,
            self.quality_vs_speed,
            self.gop_seconds,
            self.buffer_seconds,
            self.max_buffer_mb,
            self.min_free_disk_gb,
            self.output_dir,
            self.filename_prefix,
            self.capture_audio,
            self.capture_mic,
            if self.mic_device.is_empty() { "default" } else { self.mic_device.as_str() },
            self.audio_track_mode.as_str(),
            self.audio_kbps,
            self.system_volume,
            self.mic_volume,
            self.mic_noise_gate_db,
            self.play_save_chime,
            self.hotkey_save_replay,
            self.hotkey_pause,
            self.hotkey_record_toggle,
            self.hotkey_mic_mute,
            self.hotkey_open_settings,
            self.core_optimizer,
            self.mux_auto_recover,
            self.pause_on_battery,
            self.start_with_windows,
            self.allow_sw_fallback,
        )
    }

    pub fn load_from_file(path: &Path) -> Self {
        let base = Self::default();
        match fs::read_to_string(path) {
            Ok(text) => Self::parse_ini(&text, base),
            Err(_) => base,
        }
    }

    pub fn save_to_file(&self, path: &Path) -> std::io::Result<()> {
        if let Some(parent) = path.parent() {
            if !parent.as_os_str().is_empty() {
                fs::create_dir_all(parent)?;
            }
        }
        let tmp = path.with_extension("ini.tmp");
        fs::write(&tmp, self.serialize_ini())?;
        fs::rename(&tmp, path)?;
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn ini_roundtrip_20min_240fps() {
        let mut cfg = AppConfig::default();
        assert_eq!(cfg.audio_track_mode, AudioTrackMode::Separate);
        assert_eq!(cfg.mic_device, "Microphone Array");
        cfg.mic_device = "Microphone Array (Realtek(R) Audio)".to_string();
        cfg.resolution_mode = ResolutionMode::Custom;
        cfg.width = 2560;
        cfg.height = 1280;
        cfg.fps = 240;
        cfg.video_kbps = 35000;
        cfg.buffer_seconds = 1200;
        cfg.max_buffer_mb = 6144;
        cfg.audio_track_mode = AudioTrackMode::MixedAndSeparate;
        cfg.hotkey_save_replay = "Ctrl+Shift+F10".to_string();
        cfg.pause_on_battery = true;

        let serialized = cfg.serialize_ini();
        let parsed = AppConfig::parse_ini(&serialized, AppConfig::default());
        assert_eq!(cfg, parsed);
    }

    #[test]
    fn ram_estimate_math() {
        let mut cfg = AppConfig::default();
        cfg.video_kbps = 32000;
        cfg.audio_kbps = 0;
        cfg.capture_audio = false;
        cfg.capture_mic = false;
        cfg.buffer_seconds = 1200; // 20 min @ 32 Mbps = 4,800,000 KB = 4687.5 MB
        let mb = cfg.estimated_buffer_mb();
        assert!((mb - 4687.5).abs() < 0.1);

        cfg.capture_audio = true;
        cfg.capture_mic = true;
        cfg.audio_track_mode = AudioTrackMode::Separate;
        assert_eq!(cfg.active_audio_track_count(), 2);
        cfg.audio_track_mode = AudioTrackMode::MixedAndSeparate;
        assert_eq!(cfg.active_audio_track_count(), 3);
    }
}
