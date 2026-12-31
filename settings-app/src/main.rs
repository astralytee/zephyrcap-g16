#![cfg_attr(not(debug_assertions), windows_subsystem = "windows")]

mod config;
mod hotkeys;
mod ipc;
mod ui;

use config::AppConfig;
use eframe::egui;
use ui::SettingsApp;

fn main() -> eframe::Result {
    let ini_path = AppConfig::default_ini_path();

    let options = eframe::NativeOptions {
        viewport: egui::ViewportBuilder::default()
            .with_title("ZephyrCap G16 — Settings & Telemetry")
            .with_inner_size([780.0, 620.0])
            .with_min_inner_size([680.0, 520.0]),
        ..Default::default()
    };

    eframe::run_native(
        "ZephyrCap G16 Settings",
        options,
        Box::new(move |cc| {
            cc.egui_ctx.set_visuals(egui::Visuals::dark());
            Ok(Box::new(SettingsApp::new(ini_path)))
        }),
    )
}
