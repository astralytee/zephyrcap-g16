use serde::Deserialize;
use std::fs::OpenOptions;
use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::Command;

const PIPE_PATH: &str = r"\\.\pipe\ZephyrCapControl";

#[allow(dead_code)]
#[derive(Debug, Clone, Default, Deserialize)]
pub struct DaemonStatus {
    #[serde(default)]
    pub running: bool,
    #[serde(default)]
    pub paused: bool,
    #[serde(default)]
    pub battery_paused: bool,
    #[serde(default)]
    pub saving: bool,
    #[serde(default)]
    pub manual_recording: bool,
    #[serde(default)]
    pub adapter_name: String,
    #[serde(default)]
    pub mux_mode: String,
    #[serde(default)]
    pub encoder_name: String,
    #[serde(default)]
    pub codec: String,
    #[serde(default)]
    pub encoder_hardware: bool,
    #[serde(default)]
    pub zero_copy_d3d11: bool,
    #[serde(default)]
    pub desktop_width: u32,
    #[serde(default)]
    pub desktop_height: u32,
    #[serde(default)]
    pub monitor_refresh_hz: u32,
    #[serde(default)]
    pub target_width: u32,
    #[serde(default)]
    pub target_height: u32,
    #[serde(default)]
    pub target_fps: u32,
    #[serde(default)]
    pub video_bitrate_kbps: u32,
    #[serde(default)]
    pub audio_active: bool,
    #[serde(default)]
    pub mic_active: bool,
    #[serde(default)]
    pub mic_muted: bool,
    #[serde(default)]
    pub mic_device_name: String,
    #[serde(default)]
    pub available_mics: Vec<String>,
    #[serde(default)]
    pub audio_track_mode: String,
    #[serde(default)]
    pub audio_track_count: u32,
    #[serde(default)]
    pub audio_track_names: Vec<String>,
    #[serde(default)]
    pub core_optimizer: bool,
    #[serde(default)]
    pub core_summary: String,
    #[serde(default)]
    pub encoded_video_frames: u64,
    #[serde(default)]
    pub dropped_video_frames: u64,
    #[serde(default)]
    pub encoded_audio_packets: u64,
    #[serde(default)]
    pub mux_recoveries: u64,
    #[serde(default)]
    pub free_disk_gb: f64,
    #[serde(default)]
    pub buffer_seconds: f64,
    #[serde(default)]
    pub target_buffer_seconds: u32,
    #[serde(default)]
    pub buffer_bytes: u64,
    #[serde(default)]
    pub max_buffer_bytes: u64,
}

pub fn send_command(cmd: &str) -> Result<String, String> {
    use windows_sys::Win32::System::Pipes::WaitNamedPipeW;
    let wide: Vec<u16> = PIPE_PATH.encode_utf16().chain(std::iter::once(0)).collect();
    let ready = unsafe { WaitNamedPipeW(wide.as_ptr(), 150) };
    if ready == 0 {
        return Err("Daemon not running".to_string());
    }

    let mut pipe = OpenOptions::new()
        .read(true)
        .write(true)
        .open(PIPE_PATH)
        .map_err(|e| format!("Pipe open failed: {}", e))?;

    writeln!(pipe, "{}", cmd).map_err(|e| format!("Pipe write failed: {}", e))?;
    pipe.flush().map_err(|e| format!("Pipe flush failed: {}", e))?;

    let mut reader = BufReader::new(pipe);
    let mut line = String::new();
    reader
        .read_line(&mut line)
        .map_err(|e| format!("Pipe read failed: {}", e))?;
    Ok(line.trim().to_string())
}

pub fn query_status() -> Option<DaemonStatus> {
    let resp = send_command("STATUS").ok()?;
    serde_json::from_str::<DaemonStatus>(&resp).ok()
}

pub fn find_daemon_exe() -> Option<PathBuf> {
    let exe = std::env::current_exe().ok()?;
    let dir = exe.parent()?;
    let beside = dir.join("ZephyrCap.exe");
    if beside.exists() {
        return Some(beside);
    }
    if let Some(root) = dir.parent().and_then(|p| p.parent()).and_then(|p| p.parent()) {
        let dev = root.join("build").join("Release").join("ZephyrCap.exe");
        if dev.exists() {
            return Some(dev);
        }
    }
    None
}

pub fn launch_daemon() -> Result<(), String> {
    let Some(path) = find_daemon_exe() else {
        return Err("ZephyrCap.exe not found beside ZephyrCapSettings.exe".to_string());
    };
    Command::new(&path)
        .current_dir(path.parent().unwrap_or_else(|| Path::new(".")))
        .spawn()
        .map_err(|e| format!("Failed to launch ZephyrCap.exe: {}", e))?;
    Ok(())
}

pub fn open_folder(dir: &str) {
    let _ = std::fs::create_dir_all(dir);
    let _ = Command::new("explorer.exe").arg(dir).spawn();
}

pub fn query_free_disk_gb(dir: &str) -> Option<f64> {
    use windows_sys::Win32::Storage::FileSystem::GetDiskFreeSpaceExW;
    let mut p = PathBuf::from(dir);
    while !p.exists() {
        if !p.pop() {
            p = PathBuf::from(r"C:\");
            break;
        }
    }
    let wide: Vec<u16> = p.to_string_lossy().encode_utf16().chain(std::iter::once(0)).collect();
    let mut avail: u64 = 0;
    let ok = unsafe { GetDiskFreeSpaceExW(wide.as_ptr(), &mut avail, std::ptr::null_mut(), std::ptr::null_mut()) };
    if ok != 0 {
        Some(avail as f64 / (1024.0 * 1024.0 * 1024.0))
    } else {
        None
    }
}
