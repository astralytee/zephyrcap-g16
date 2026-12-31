use crate::config::{AppConfig, AudioTrackMode, RateControlMode, ResolutionMode, VideoCodec};
use crate::hotkeys;
use crate::ipc::{self, DaemonStatus};
use eframe::egui::{self, Color32, RichText, Stroke};
use std::path::PathBuf;
use std::time::{Duration, Instant};

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum Tab {
    Video,
    Replay,
    Hotkeys,
    Audio,
    Tuning,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
enum BindingTarget {
    SaveReplay,
    Pause,
    RecordToggle,
    MicMute,
    OpenSettings,
}

pub struct SettingsApp {
    ini_path: PathBuf,
    saved_cfg: AppConfig,
    cfg: AppConfig,
    tab: Tab,
    status: Option<DaemonStatus>,
    last_poll: Instant,
    binding: Option<BindingTarget>,
    toast: Option<(String, Instant, bool)>,
    free_disk_gb: Option<f64>,
}

impl SettingsApp {
    pub fn new(ini_path: PathBuf) -> Self {
        let cfg = AppConfig::load_from_file(&ini_path);
        let free_disk_gb = ipc::query_free_disk_gb(&cfg.output_dir);
        let status = ipc::query_status();
        Self {
            ini_path,
            saved_cfg: cfg.clone(),
            cfg,
            tab: Tab::Video,
            status,
            last_poll: Instant::now(),
            binding: None,
            toast: None,
            free_disk_gb,
        }
    }

    fn set_toast(&mut self, msg: impl Into<String>, is_err: bool) {
        self.toast = Some((msg.into(), Instant::now(), is_err));
    }

    fn apply_and_reload(&mut self) {
        if let Err(e) = self.cfg.save_to_file(&self.ini_path) {
            self.set_toast(format!("Failed to save config: {}", e), true);
            return;
        }
        self.saved_cfg = self.cfg.clone();
        self.free_disk_gb = ipc::query_free_disk_gb(&self.cfg.output_dir);

        match ipc::send_command("RELOAD") {
            Ok(_) => self.set_toast("Saved & live-reloaded ZephyrCap G16 daemon!", false),
            Err(_) => self.set_toast("Saved zephyrcap.ini (start daemon to apply live).", false),
        }
    }

    fn draw_telemetry_header(&mut self, ui: &mut egui::Ui) {
        egui::Frame::group(ui.style())
            .fill(Color32::from_rgb(18, 21, 29))
            .stroke(Stroke::new(1.0_f32, Color32::from_rgb(42, 48, 64)))
            .corner_radius(8.0)
            .inner_margin(12.0)
            .show(ui, |ui| {
                ui.horizontal(|ui| {
                    let (dot_color, state_label) = match &self.status {
                        Some(st) if st.manual_recording => (Color32::from_rgb(244, 63, 94), "RECORDING"),
                        Some(st) if st.paused || st.battery_paused => (Color32::from_rgb(250, 204, 21), "PAUSED"),
                        Some(st) if st.running => (Color32::from_rgb(16, 185, 129), "BUFFERING LIVE"),
                        _ => (Color32::from_rgb(148, 163, 184), "DAEMON STOPPED"),
                    };

                    ui.label(RichText::new("●").color(dot_color).size(16.0));
                    ui.label(RichText::new("ZephyrCap G16").strong().size(17.0).color(Color32::WHITE));
                    ui.label(RichText::new(state_label).strong().color(dot_color));

                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui.button("Open Clips").clicked() {
                            ipc::open_folder(&self.cfg.output_dir);
                        }
                        if self.status.is_some() {
                            if ui.button("Stop Daemon").clicked() {
                                let _ = ipc::send_command("QUIT");
                                self.status = None;
                                self.set_toast("Stopped ZephyrCap.exe daemon.", false);
                            }
                            let is_paused = self.status.as_ref().map(|s| s.paused).unwrap_or(false);
                            if ui.button(if is_paused { "Resume" } else { "Pause" }).clicked() {
                                let _ = ipc::send_command(if is_paused { "RESUME" } else { "PAUSE" });
                            }
                            if ui
                                .add(egui::Button::new(RichText::new("Save Replay").strong().color(Color32::WHITE))
                                    .fill(Color32::from_rgb(220, 38, 38)))
                                .clicked()
                            {
                                match ipc::send_command("SAVE") {
                                    Ok(_) => self.set_toast("Triggered instant replay save!", false),
                                    Err(e) => self.set_toast(e, true),
                                }
                            }
                        } else if ui
                            .add(egui::Button::new(RichText::new("Start Daemon").strong().color(Color32::WHITE))
                                .fill(Color32::from_rgb(16, 185, 129)))
                            .clicked()
                        {
                            match ipc::launch_daemon() {
                                Ok(()) => self.set_toast("Launched ZephyrCap.exe!", false),
                                Err(e) => self.set_toast(e, true),
                            }
                        }
                    });
                });

                ui.add_space(6.0);
                if let Some(st) = &self.status {
                    ui.horizontal_wrapped(|ui| {
                        ui.label(RichText::new(format!("GPU: {} ({})", st.adapter_name, st.mux_mode)).color(Color32::from_rgb(186, 230, 253)));
                        ui.separator();
                        ui.label(RichText::new(format!(
                            "Encoder: {} [{}]{}",
                            st.encoder_name,
                            st.codec.to_uppercase(),
                            if st.zero_copy_d3d11 { " • Zero-Copy" } else { "" }
                        )).color(Color32::from_rgb(167, 243, 208)));
                        ui.separator();
                        ui.label(format!(
                            "{}x{} @ {} FPS • Encoded: {} • Dropped: {}",
                            st.target_width, st.target_height, st.target_fps,
                            st.encoded_video_frames, st.dropped_video_frames
                        ));
                        if st.audio_active && st.audio_track_count > 0 {
                            ui.separator();
                            let names = if st.audio_track_names.is_empty() {
                                format!("{} track(s)", st.audio_track_count)
                            } else {
                                format!("{} tracks ({})", st.audio_track_count, st.audio_track_names.join(" + "))
                            };
                            ui.label(RichText::new(format!("Audio: {}", names)).color(Color32::from_rgb(196, 181, 253)));
                        }
                    });
                    ui.add_space(4.0);
                    ui.horizontal(|ui| {
                        let fill = if st.target_buffer_seconds > 0 {
                            (st.buffer_seconds / st.target_buffer_seconds as f64).clamp(0.0, 1.0) as f32
                        } else {
                            0.0
                        };
                        let buf_mb = st.buffer_bytes as f64 / (1024.0 * 1024.0);
                        let max_mb = st.max_buffer_bytes as f64 / (1024.0 * 1024.0);
                        ui.add(
                            egui::ProgressBar::new(fill)
                                .desired_width(260.0)
                                .text(format!("Replay: {:.0}s / {}s", st.buffer_seconds, st.target_buffer_seconds)),
                        );
                        ui.label(format!("RAM: {:.0} / {:.0} MB", buf_mb, max_mb));
                        if st.free_disk_gb >= 0.0 {
                            let disk_col = if st.free_disk_gb < self.cfg.min_free_disk_gb as f64 + 5.0 {
                                Color32::from_rgb(248, 113, 113)
                            } else {
                                Color32::from_rgb(148, 163, 184)
                            };
                            ui.separator();
                            ui.label(RichText::new(format!("Free Disk: {:.1} GB", st.free_disk_gb)).color(disk_col));
                        }
                    });
                } else {
                    ui.label(
                        RichText::new("ZephyrCap.exe is not currently running. Configure settings below and click 'Start Daemon' or 'Apply & Live Reload'.")
                            .color(Color32::from_rgb(148, 163, 184)),
                    );
                }
            });
    }

    fn draw_video_tab(&mut self, ui: &mut egui::Ui) {
        ui.heading("One-Click Zephyrus G16 Profiles");
        ui.horizontal_wrapped(|ui| {
            if ui.button("Source 240fps Competitive (5m)").clicked() {
                self.cfg.apply_preset("source_240_comp");
            }
            if ui.button("Source 240fps Archive (20m)").clicked() {
                self.cfg.apply_preset("source_240_20m");
            }
            if ui.button("2560x1280 @ 240fps (10m)").clicked() {
                self.cfg.apply_preset("2560x1280_240");
            }
            if ui.button("1080p @ 120fps Lightweight (20m)").clicked() {
                self.cfg.apply_preset("1080p_120");
            }
            if ui.button("Battery Saver 720p60").clicked() {
                self.cfg.apply_preset("eco_720p60");
            }
        });

        ui.add_space(10.0);
        ui.separator();
        ui.heading("Resolution & Frame Rate");

        ui.horizontal(|ui| {
            ui.selectable_value(&mut self.cfg.resolution_mode, ResolutionMode::Source, "Source (Native 2560x1600, Zero Scaling)");
            ui.selectable_value(&mut self.cfg.resolution_mode, ResolutionMode::Custom, "Preset / Custom Resolution");
        });

        if self.cfg.resolution_mode == ResolutionMode::Custom {
            ui.horizontal_wrapped(|ui| {
                for &(label, w, h) in &[
                    ("2560x1600 (16:10)", 2560u32, 1600u32),
                    ("2560x1280 (2:1)", 2560, 1280),
                    ("2560x1440 (16:9)", 2560, 1440),
                    ("1920x1200 (16:10)", 1920, 1200),
                    ("1920x1080 (16:9)", 1920, 1080),
                    ("1280x720", 1280, 720),
                ] {
                    if ui.selectable_label(self.cfg.width == w && self.cfg.height == h, label).clicked() {
                        self.cfg.width = w;
                        self.cfg.height = h;
                    }
                }
            });
            ui.horizontal(|ui| {
                ui.label("Custom W x H:");
                ui.add(egui::DragValue::new(&mut self.cfg.width).range(320..=3840).speed(2));
                ui.label("x");
                ui.add(egui::DragValue::new(&mut self.cfg.height).range(240..=2160).speed(2));
            });
        }

        ui.add_space(6.0);
        ui.horizontal(|ui| {
            ui.label("Target FPS:");
            for &f in &[30u32, 60, 120, 144, 165, 240] {
                if ui.selectable_label(self.cfg.fps == f, format!("{}", f)).clicked() {
                    self.cfg.fps = f;
                }
            }
            ui.add(egui::Slider::new(&mut self.cfg.fps, 15..=240).suffix(" fps"));
        });

        ui.add_space(10.0);
        ui.separator();
        ui.heading("Hardware Encoder (RTX 5070 Ti 9th-Gen NVENC / Intel Arc QSV)");

        egui::ComboBox::from_label("Video Codec")
            .selected_text(self.cfg.codec.label())
            .show_ui(ui, |ui| {
                ui.selectable_value(&mut self.cfg.codec, VideoCodec::Hevc, VideoCodec::Hevc.label());
                ui.selectable_value(&mut self.cfg.codec, VideoCodec::H264, VideoCodec::H264.label());
                ui.selectable_value(&mut self.cfg.codec, VideoCodec::Av1, VideoCodec::Av1.label());
            });

        egui::ComboBox::from_label("Rate Control")
            .selected_text(self.cfg.rate_control.label())
            .show_ui(ui, |ui| {
                ui.selectable_value(&mut self.cfg.rate_control, RateControlMode::Vbr, RateControlMode::Vbr.label());
                ui.selectable_value(&mut self.cfg.rate_control, RateControlMode::Cbr, RateControlMode::Cbr.label());
                ui.selectable_value(&mut self.cfg.rate_control, RateControlMode::Quality, RateControlMode::Quality.label());
            });

        ui.add(egui::Slider::new(&mut self.cfg.video_kbps, 2000..=100000).step_by(1000.0).text("Video Bitrate (kbps)"));
        ui.horizontal(|ui| {
            ui.label("NVENC Speed/Quality:");
            for &(lbl, val) in &[("P1 Ultra-Fast (240fps)", 10u32), ("P2 Fast", 20), ("P4 Balanced", 50), ("P6 Quality", 80)] {
                if ui.selectable_label(self.cfg.quality_vs_speed == val, lbl).clicked() {
                    self.cfg.quality_vs_speed = val;
                }
            }
        });
        ui.add(egui::Slider::new(&mut self.cfg.gop_seconds, 1..=5).text("Keyframe Interval (GOP seconds)"));
    }

    fn draw_replay_tab(&mut self, ui: &mut egui::Ui) {
        ui.heading("Rolling RAM Replay Buffer (Up to 20 Minutes)");
        ui.horizontal_wrapped(|ui| {
            for &(lbl, sec) in &[
                ("30s", 30u32),
                ("1m", 60),
                ("2m", 120),
                ("5m", 300),
                ("10m", 600),
                ("15m", 900),
                ("20m (Max)", 1200),
            ] {
                if ui.selectable_label(self.cfg.buffer_seconds == sec, lbl).clicked() {
                    self.cfg.buffer_seconds = sec;
                }
            }
        });
        ui.add(
            egui::Slider::new(&mut self.cfg.buffer_seconds, 15..=1200)
                .text("Recording Length (seconds)")
                .custom_formatter(|v, _| {
                    let s = v as u32;
                    format!("{}m {:02}s ({}s)", s / 60, s % 60, s)
                }),
        );

        ui.add_space(6.0);
        let est_mb = self.cfg.estimated_buffer_mb();
        let cap_mb = self.cfg.max_buffer_mb as f64;
        let warn_cap = est_mb > cap_mb;

        egui::Frame::group(ui.style())
            .fill(if warn_cap { Color32::from_rgb(69, 26, 26) } else { Color32::from_rgb(20, 30, 42) })
            .corner_radius(6.0)
            .inner_margin(10.0)
            .show(ui, |ui| {
                ui.label(
                    RichText::new(format!(
                        "Estimated RAM & Clip Size: {:.0} MB ({:.2} GB) — {:.1}% of 32 GB LPDDR5X",
                        est_mb,
                        est_mb / 1024.0,
                        (est_mb / 32768.0) * 100.0
                    ))
                    .strong(),
                );
                if warn_cap {
                    ui.horizontal(|ui| {
                        ui.label(
                            RichText::new("RAM Ceiling is lower than estimated size; oldest frames will be evicted early.")
                                .color(Color32::from_rgb(252, 165, 165)),
                        );
                        if ui.button("Auto-Fit RAM Ceiling").clicked() {
                            self.cfg.max_buffer_mb = ((est_mb * 1.15) as u32).clamp(512, 16384);
                        }
                    });
                }
            });

        ui.add_space(6.0);
        ui.add(egui::Slider::new(&mut self.cfg.max_buffer_mb, 512..=16384).step_by(256.0).text("Hard RAM Ceiling (MB)"));

        ui.add_space(10.0);
        ui.separator();
        ui.heading("Storage & Output Folder");

        ui.horizontal(|ui| {
            ui.label("Clips Folder:");
            ui.add(egui::TextEdit::singleline(&mut self.cfg.output_dir).desired_width(360.0));
            if ui.button("Browse...").clicked() {
                if let Some(folder) = rfd::FileDialog::new().pick_folder() {
                    self.cfg.output_dir = folder.to_string_lossy().to_string();
                    self.free_disk_gb = ipc::query_free_disk_gb(&self.cfg.output_dir);
                }
            }
        });
        ui.horizontal(|ui| {
            ui.label("Filename Prefix:");
            ui.add(egui::TextEdit::singleline(&mut self.cfg.filename_prefix).desired_width(180.0));
        });
        ui.add(egui::Slider::new(&mut self.cfg.min_free_disk_gb, 1..=50).text("Min Free Disk Safety Guard (GB)"));
        if let Some(free) = self.free_disk_gb {
            ui.label(format!("Current drive free space: {:.1} GB", free));
        }
    }

    fn draw_hotkeys_tab(&mut self, ui: &mut egui::Ui, ctx: &egui::Context) {
        ui.heading("Global Hotkeys (Click to Rebind, Esc to Cancel)");
        ui.add_space(4.0);

        if let Some(target) = self.binding {
            ctx.input(|i| {
                if i.key_pressed(egui::Key::Escape) {
                    self.binding = None;
                    return;
                }
                for ev in &i.events {
                    if let egui::Event::Key { key, pressed: true, modifiers, .. } = ev {
                        if let Some(combo) = hotkeys::format_combo(*modifiers, *key) {
                            match target {
                                BindingTarget::SaveReplay => self.cfg.hotkey_save_replay = combo,
                                BindingTarget::Pause => self.cfg.hotkey_pause = combo,
                                BindingTarget::RecordToggle => self.cfg.hotkey_record_toggle = combo,
                                BindingTarget::MicMute => self.cfg.hotkey_mic_mute = combo,
                                BindingTarget::OpenSettings => self.cfg.hotkey_open_settings = combo,
                            }
                            self.binding = None;
                            break;
                        }
                    }
                }
            });
        }

        let rows = [
            ("Save Replay Buffer", BindingTarget::SaveReplay),
            ("Pause / Resume Buffering", BindingTarget::Pause),
            ("Start / Stop Manual Recording", BindingTarget::RecordToggle),
            ("Toggle Microphone Mute", BindingTarget::MicMute),
            ("Open Settings App", BindingTarget::OpenSettings),
        ];

        egui::Grid::new("hotkeys_grid").num_columns(3).spacing([16.0, 10.0]).show(ui, |ui| {
            for (label, target) in rows {
                ui.label(RichText::new(label).strong());
                let cur = match target {
                    BindingTarget::SaveReplay => &self.cfg.hotkey_save_replay,
                    BindingTarget::Pause => &self.cfg.hotkey_pause,
                    BindingTarget::RecordToggle => &self.cfg.hotkey_record_toggle,
                    BindingTarget::MicMute => &self.cfg.hotkey_mic_mute,
                    BindingTarget::OpenSettings => &self.cfg.hotkey_open_settings,
                };
                let is_listening = self.binding == Some(target);
                let btn_text = if is_listening {
                    "Press key combo...".to_string()
                } else {
                    cur.clone()
                };
                let btn = egui::Button::new(RichText::new(btn_text).monospace())
                    .min_size(egui::vec2(170.0, 28.0))
                    .fill(if is_listening { Color32::from_rgb(185, 28, 28) } else { Color32::from_rgb(30, 35, 48) });
                if ui.add(btn).clicked() {
                    self.binding = if is_listening { None } else { Some(target) };
                }
                ui.end_row();
            }
        });

        let conflicts = hotkeys::find_conflicts(&[
            ("Save", &self.cfg.hotkey_save_replay),
            ("Pause", &self.cfg.hotkey_pause),
            ("Record", &self.cfg.hotkey_record_toggle),
            ("Mic", &self.cfg.hotkey_mic_mute),
            ("Settings", &self.cfg.hotkey_open_settings),
        ]);
        if !conflicts.is_empty() {
            ui.add_space(8.0);
            ui.label(
                RichText::new(format!("Warning: duplicate hotkey binding detected: {}", conflicts.join(", ")))
                    .color(Color32::from_rgb(248, 113, 113)),
            );
        }
    }

    fn draw_audio_tab(&mut self, ui: &mut egui::Ui) {
        ui.heading("Multi-Track WASAPI Audio Recording");
        ui.add_space(4.0);

        egui::ComboBox::from_label("MP4 Audio Track Mode")
            .selected_text(self.cfg.audio_track_mode.label())
            .width(360.0)
            .show_ui(ui, |ui| {
                ui.selectable_value(
                    &mut self.cfg.audio_track_mode,
                    AudioTrackMode::Separate,
                    AudioTrackMode::Separate.label(),
                );
                ui.selectable_value(
                    &mut self.cfg.audio_track_mode,
                    AudioTrackMode::MixedAndSeparate,
                    AudioTrackMode::MixedAndSeparate.label(),
                );
                ui.selectable_value(
                    &mut self.cfg.audio_track_mode,
                    AudioTrackMode::Single,
                    AudioTrackMode::Single.label(),
                );
            });

        let track_preview: Vec<&str> = match (self.cfg.capture_audio, self.cfg.capture_mic) {
            (false, false) => vec![],
            (true, false) => vec!["Track 1: System Audio"],
            (false, true) => vec!["Track 1: Microphone"],
            (true, true) => match self.cfg.audio_track_mode {
                AudioTrackMode::Single => vec!["Track 1: Mixed Audio (System + Mic)"],
                AudioTrackMode::Separate => vec!["Track 1: System Audio", "Track 2: Microphone"],
                AudioTrackMode::MixedAndSeparate => vec![
                    "Track 1: Mixed Audio",
                    "Track 2: System Audio",
                    "Track 3: Microphone",
                ],
            },
        };

        egui::Frame::group(ui.style())
            .fill(Color32::from_rgb(20, 26, 38))
            .corner_radius(6.0)
            .inner_margin(8.0)
            .show(ui, |ui| {
                if track_preview.is_empty() {
                    ui.label(RichText::new("MP4 Audio Output: Disabled (video-only)").color(Color32::from_rgb(148, 163, 184)));
                } else {
                    ui.label(
                        RichText::new(format!("MP4 Audio Output: {}", track_preview.join("  •  ")))
                            .strong()
                            .color(Color32::from_rgb(196, 181, 253)),
                    );
                    let hint = match self.cfg.audio_track_mode {
                        AudioTrackMode::Separate => "Independent stereo AAC tracks for DaVinci Resolve, Premiere Pro, CapCut, and Audacity.",
                        AudioTrackMode::MixedAndSeparate => "Track 1 plays both sources in Discord/WMP; Tracks 2 & 3 stay isolated for editing.",
                        AudioTrackMode::Single => "Single combined stereo AAC track (lowest overhead).",
                    };
                    ui.label(RichText::new(hint).small().color(Color32::from_rgb(148, 163, 184)));
                }
            });

        ui.add_space(8.0);
        ui.checkbox(&mut self.cfg.capture_audio, "Capture System Audio (Games + Discord Loopback)");
        ui.add_enabled(
            self.cfg.capture_audio,
            egui::Slider::new(&mut self.cfg.system_volume, 0..=200).suffix("%").text("System Audio Gain"),
        );

        ui.add_space(6.0);
        ui.checkbox(&mut self.cfg.capture_mic, "Capture Microphone");
        ui.add_enabled_ui(self.cfg.capture_mic, |ui| {
            let selected_label = if self.cfg.mic_device.eq_ignore_ascii_case("default") || self.cfg.mic_device.is_empty() {
                "Windows Default Microphone".to_string()
            } else {
                self.cfg.mic_device.clone()
            };
            egui::ComboBox::from_label("Microphone Input Device")
                .selected_text(selected_label)
                .width(340.0)
                .show_ui(ui, |ui| {
                    ui.selectable_value(
                        &mut self.cfg.mic_device,
                        "Microphone Array".to_string(),
                        "Microphone Array (Auto-Match Built-in Array)",
                    );
                    ui.selectable_value(
                        &mut self.cfg.mic_device,
                        "default".to_string(),
                        "Windows Default Microphone",
                    );
                    if let Some(st) = &self.status {
                        for dev in &st.available_mics {
                            ui.selectable_value(&mut self.cfg.mic_device, dev.clone(), dev);
                        }
                    }
                });
            if let Some(st) = &self.status {
                if !st.mic_device_name.is_empty() {
                    ui.label(
                        RichText::new(format!("Active microphone: {}", st.mic_device_name))
                            .small()
                            .color(Color32::from_rgb(52, 211, 153)),
                    );
                }
            }
            ui.add(egui::Slider::new(&mut self.cfg.mic_volume, 0..=200).suffix("%").text("Microphone Gain"));
            ui.add(
                egui::Slider::new(&mut self.cfg.mic_noise_gate_db, -80..=-10)
                    .text("Mic Noise Gate (-80 dB = Off)")
                    .suffix(" dB"),
            );
        });

        ui.add_space(8.0);
        ui.horizontal(|ui| {
            ui.label("AAC Bitrate (per track):");
            for &kbps in &[128u32, 192] {
                if ui.selectable_label(self.cfg.audio_kbps == kbps, format!("{} kbps", kbps)).clicked() {
                    self.cfg.audio_kbps = kbps;
                }
            }
        });
        ui.checkbox(&mut self.cfg.play_save_chime, "Play subtle confirmation chime when clip saves");
    }

    fn draw_tuning_tab(&mut self, ui: &mut egui::Ui) {
        ui.heading("ASUS ROG Zephyrus G16 (GU605CR) Hardware Tuning");
        ui.checkbox(
            &mut self.cfg.core_optimizer,
            "Arrow Lake E-Core Isolation (Capture/Encode on E-cores 0x03FC, Flush on LPE 0xC000, 6 P-cores 0x3C03 100% free)",
        );
        ui.checkbox(
            &mut self.cfg.mux_auto_recover,
            "Dynamic MUX / Advanced Optimus Auto-Recovery (seamless switch between RTX 5070 Ti & Intel Arc 140T)",
        );
        ui.checkbox(
            &mut self.cfg.pause_on_battery,
            "Auto-Pause Buffering on Battery Power (lets RTX 5070 Ti sleep when unplugged)",
        );
        ui.checkbox(&mut self.cfg.start_with_windows, "Launch ZephyrCap G16 automatically at Windows login");
        ui.checkbox(&mut self.cfg.allow_sw_fallback, "Allow Software Encoder Fallback (not recommended for 240 FPS)");

        if let Some(st) = &self.status {
            ui.add_space(10.0);
            ui.separator();
            ui.label(RichText::new(format!("Detected CPU Topology: {}", st.core_summary)).monospace());
            ui.label(RichText::new(format!("MUX Recoveries This Session: {}", st.mux_recoveries)).monospace());
        }
    }
}

impl eframe::App for SettingsApp {
    fn update(&mut self, ctx: &egui::Context, _frame: &mut eframe::Frame) {
        if self.last_poll.elapsed() >= Duration::from_millis(600) {
            self.status = ipc::query_status();
            self.last_poll = Instant::now();
        }
        ctx.request_repaint_after(Duration::from_millis(600));

        egui::TopBottomPanel::top("header_panel")
            .frame(egui::Frame::NONE.fill(Color32::from_rgb(13, 15, 20)).inner_margin(10.0))
            .show(ctx, |ui| {
                self.draw_telemetry_header(ui);
                ui.add_space(8.0);
                ui.horizontal(|ui| {
                    ui.selectable_value(&mut self.tab, Tab::Video, "Video & Quality");
                    ui.selectable_value(&mut self.tab, Tab::Replay, "Replay & Storage");
                    ui.selectable_value(&mut self.tab, Tab::Hotkeys, "Hotkeys");
                    ui.selectable_value(&mut self.tab, Tab::Audio, "Audio");
                    ui.selectable_value(&mut self.tab, Tab::Tuning, "Zephyrus G16");
                });
            });

        egui::TopBottomPanel::bottom("footer_panel")
            .frame(egui::Frame::NONE.fill(Color32::from_rgb(18, 21, 29)).inner_margin(10.0))
            .show(ctx, |ui| {
                ui.horizontal(|ui| {
                    let dirty = self.cfg != self.saved_cfg;
                    if let Some((msg, at, is_err)) = &self.toast {
                        if at.elapsed() < Duration::from_secs(5) {
                            let col = if *is_err { Color32::from_rgb(248, 113, 113) } else { Color32::from_rgb(52, 211, 153) };
                            ui.label(RichText::new(msg).color(col));
                        }
                    } else if dirty {
                        ui.label(RichText::new("Unsaved changes").color(Color32::from_rgb(250, 204, 21)));
                    } else {
                        ui.label(RichText::new(format!("Config: {}", self.ini_path.display())).small().color(Color32::from_rgb(148, 163, 184)));
                    }

                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if ui
                            .add(egui::Button::new(RichText::new("Apply & Live Reload").strong().color(Color32::WHITE))
                                .fill(Color32::from_rgb(37, 99, 235)))
                            .clicked()
                        {
                            self.apply_and_reload();
                        }
                        if ui.add_enabled(dirty, egui::Button::new("Revert")).clicked() {
                            self.cfg = self.saved_cfg.clone();
                        }
                        if ui.button("Reset Defaults").clicked() {
                            self.cfg = AppConfig::default();
                        }
                    });
                });
            });

        egui::CentralPanel::default()
            .frame(egui::Frame::NONE.fill(Color32::from_rgb(13, 15, 20)).inner_margin(14.0))
            .show(ctx, |ui| {
                egui::ScrollArea::vertical().show(ui, |ui| match self.tab {
                    Tab::Video => self.draw_video_tab(ui),
                    Tab::Replay => self.draw_replay_tab(ui),
                    Tab::Hotkeys => self.draw_hotkeys_tab(ui, ctx),
                    Tab::Audio => self.draw_audio_tab(ui),
                    Tab::Tuning => self.draw_tuning_tab(ui),
                });
            });
    }
}
