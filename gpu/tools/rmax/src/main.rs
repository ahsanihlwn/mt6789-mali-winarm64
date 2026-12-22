#![windows_subsystem = "windows"]

mod compat;
mod driver;
mod theme;
mod ui;

use driver::dummy::DummyMaliG57Driver;
use driver::mali_wddm::MaliWddmDriver;
use driver::{
    DetectionMethod, DevfreqGovernor, GameProfile, GpuDriver, OverlayLayout, OverlayPosition,
    TuningPreset, VideoCodec, AudioSource,
};
use std::rc::Rc;
use std::time::Duration;
use windows_reactor::*;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ActiveTab {
    Home,
    Games,
    Tuning,
    Record,
    Overlay,
    About,
}

impl ActiveTab {
    pub fn label(self) -> &'static str {
        match self {
            Self::Home => "Home",
            Self::Games => "Games",
            Self::Tuning => "Tuning",
            Self::Record => "Record",
            Self::Overlay => "Overlay",
            Self::About => "About",
        }
    }

    pub fn tag(self) -> &'static str {
        match self {
            Self::Home => "home",
            Self::Games => "games",
            Self::Tuning => "tuning",
            Self::Record => "record",
            Self::Overlay => "overlay",
            Self::About => "about",
        }
    }

    fn from_tag(tag: &str) -> Self {
        match tag {
            "games" => Self::Games,
            "tuning" => Self::Tuning,
            "record" => Self::Record,
            "overlay" => Self::Overlay,
            "about" => Self::About,
            _ => Self::Home,
        }
    }
}

pub struct UiState {
    pub active_tab: ActiveTab,
    pub tuning_draft: driver::TuningConfig,
    pub record_draft: driver::RecordConfig,
    pub overlay_draft: driver::OverlayConfig,
    pub status_toast: Option<String>,
    pub new_game_title: String,
    pub new_game_exec: String,
    pub compat_target_path: String,
    pub compat_toast: Option<String>,
    pub api_stack: compat::ApiStackStatus,
}

#[derive(Clone)]
pub enum Message {
    Navigate(String),
    Tick,

    // Tuning
    TuningPreset(TuningPreset),
    TuningMinClock(f64),
    TuningMaxClock(f64),
    TuningVoltage(f64),
    TuningThermal(f64),
    TuningPower(f64),
    TuningGovernor(DevfreqGovernor),
    TuningCoreToggle(usize),
    TuningApply,
    TuningReset,

    // Games
    DetectorEnabled(bool),
    DetectorMethod(DetectionMethod),
    NewGameTitle(Rc<str>),
    NewGameExec(Rc<str>),
    AddGame,
    RemoveGame(usize),
    SimLaunch(usize),
    GameAutoBoost(usize, bool),
    GamePreset(usize, TuningPreset),

    // Universal Game Compatibility Layer (DXVK / vkd3d-proton / Pagefile)
    CompatTargetPath(Rc<str>),
    CompatApply(compat::CompatMode),
    CompatEnablePagefile,
    CompatRefreshStack,

    // Record
    ToggleRecording,
    SaveReplay,
    RecordResolution(String),
    RecordFps(u32),
    RecordCodec(VideoCodec),
    RecordBitrate(f64),
    RecordAudio(AudioSource),
    RecordReplay(bool),
    RecordReplaySeconds(u32),
    DeleteClip(usize),

    // Overlay
    OverlayEnabled(bool),
    OverlayPosition(OverlayPosition),
    OverlayLayout(OverlayLayout),
    OverlayOpacity(f64),
    OverlayMetric(&'static str, bool),
}

pub(crate) struct RMaxApp {
    driver: Box<dyn GpuDriver>,
    ui: UiState,
    tick_timer: Option<ComponentTimer>,
}

impl RMaxApp {
    fn new(context: &ComponentContext<Self>) -> Self {
        let driver: Box<dyn GpuDriver> = match MaliWddmDriver::open() {
            Some(hw) => Box::new(hw),
            None => Box::new(DummyMaliG57Driver::new()),
        };
        let tuning = driver.get_tuning();
        let record = driver.get_record_config();
        let overlay = driver.get_overlay_config();
        let tick_timer = Some(context.set_local_timeout(Duration::from_millis(500), || Message::Tick));
        Self {
            driver,
            ui: UiState {
                active_tab: ActiveTab::Home,
                tuning_draft: tuning,
                record_draft: record,
                overlay_draft: overlay,
                status_toast: None,
                new_game_title: String::new(),
                new_game_exec: String::new(),
                compat_target_path: String::new(),
                compat_toast: None,
                api_stack: compat::probe_api_stack_status(),
            },
            tick_timer,
        }
    }
}

impl Component for RMaxApp {
    type Input = ();
    type Message = Message;

    fn create(_input: &(), context: &ComponentContext<Self>) -> Self {
        Self::new(context)
    }

    fn update(&mut self, message: Message, context: &ComponentContext<Self>) {
        match message {
            Message::Navigate(tag) => {
                self.ui.active_tab = ActiveTab::from_tag(&tag);
            }
            Message::Tick => {
                self.driver.tick(0.5);
                self.tick_timer =
                    Some(context.set_local_timeout(Duration::from_millis(500), || Message::Tick));
            }

            Message::TuningPreset(preset) => {
                if preset == TuningPreset::Custom {
                    self.ui.tuning_draft.preset = TuningPreset::Custom;
                } else {
                    self.ui.tuning_draft = self.driver.preset_config(preset);
                }
            }
            Message::TuningMinClock(v) => {
                let (lo, hi) = self.driver.clock_bounds_mhz();
                self.ui.tuning_draft.min_clock_mhz = (v as u32).clamp(lo, hi);
                if self.ui.tuning_draft.min_clock_mhz > self.ui.tuning_draft.max_clock_mhz {
                    self.ui.tuning_draft.max_clock_mhz = self.ui.tuning_draft.min_clock_mhz;
                }
                self.ui.tuning_draft.preset = TuningPreset::Custom;
            }
            Message::TuningMaxClock(v) => {
                let (lo, hi) = self.driver.clock_bounds_mhz();
                self.ui.tuning_draft.max_clock_mhz = (v as u32).clamp(lo, hi);
                if self.ui.tuning_draft.max_clock_mhz < self.ui.tuning_draft.min_clock_mhz {
                    self.ui.tuning_draft.min_clock_mhz = self.ui.tuning_draft.max_clock_mhz;
                }
                self.ui.tuning_draft.preset = TuningPreset::Custom;
            }
            Message::TuningVoltage(v) => {
                self.ui.tuning_draft.voltage_offset_mv = v as i32;
                self.ui.tuning_draft.preset = TuningPreset::Custom;
            }
            Message::TuningThermal(v) => {
                self.ui.tuning_draft.thermal_limit_c = v as u32;
                self.ui.tuning_draft.preset = TuningPreset::Custom;
            }
            Message::TuningPower(v) => {
                self.ui.tuning_draft.power_cap_watts = (v as f32 * 10.0).round() / 10.0;
                self.ui.tuning_draft.preset = TuningPreset::Custom;
            }
            Message::TuningGovernor(g) => {
                self.ui.tuning_draft.governor = g;
                self.ui.tuning_draft.preset = TuningPreset::Custom;
            }
            Message::TuningCoreToggle(idx) => {
                if idx < 3 {
                    let enabled_count = self.ui.tuning_draft.core_mask.iter().filter(|&&c| c).count();
                    let active = self.ui.tuning_draft.core_mask[idx];
                    if !active || enabled_count > 1 {
                        self.ui.tuning_draft.core_mask[idx] = !active;
                        self.ui.tuning_draft.preset = TuningPreset::Custom;
                    }
                }
            }
            Message::TuningApply => {
                self.driver.apply_tuning(self.ui.tuning_draft.clone());
                self.ui.tuning_draft = self.driver.get_tuning();
                self.ui.status_toast = Some(if self.driver.identity().is_dummy {
                    "Tuning profile committed to driver stub.".to_string()
                } else {
                    format!(
                        "Applied to Mali KMD: {}-{} MHz · {} °C ceiling.",
                        self.ui.tuning_draft.min_clock_mhz,
                        self.ui.tuning_draft.max_clock_mhz,
                        self.ui.tuning_draft.thermal_limit_c
                    )
                });
            }
            Message::TuningReset => {
                self.ui.tuning_draft = self.driver.reset_tuning();
                self.ui.status_toast = Some(if self.driver.identity().is_dummy {
                    "Restored Balanced defaults.".to_string()
                } else {
                    format!(
                        "Reset Mali KMD to Auto defaults ({}-{} MHz · {} °C).",
                        self.ui.tuning_draft.min_clock_mhz,
                        self.ui.tuning_draft.max_clock_mhz,
                        self.ui.tuning_draft.thermal_limit_c
                    )
                });
            }

            Message::DetectorEnabled(v) => {
                let mut det = self.driver.get_detector_config();
                det.enabled = v;
                self.driver.set_detector_config(det);
                self.ui.tuning_draft = self.driver.get_tuning();
            }
            Message::DetectorMethod(m) => {
                let mut det = self.driver.get_detector_config();
                det.method = m;
                self.driver.set_detector_config(det);
                self.ui.tuning_draft = self.driver.get_tuning();
            }
            Message::NewGameTitle(v) => self.ui.new_game_title = v.to_string(),
            Message::NewGameExec(v) => self.ui.new_game_exec = v.to_string(),
            Message::AddGame => {
                if !self.ui.new_game_title.trim().is_empty() && !self.ui.new_game_exec.trim().is_empty() {
                    self.driver.add_game_profile(GameProfile {
                        title: self.ui.new_game_title.trim().to_string(),
                        executable_or_pkg: self.ui.new_game_exec.trim().to_string(),
                        target_preset: TuningPreset::Performance,
                        force_overlay: true,
                        auto_boost: true,
                    });
                    self.ui.new_game_title.clear();
                    self.ui.new_game_exec.clear();
                }
            }
            Message::RemoveGame(idx) => {
                self.driver.remove_game_profile(idx);
                self.ui.tuning_draft = self.driver.get_tuning();
            }
            Message::SimLaunch(idx) => {
                let mut det = self.driver.get_detector_config();
                det.active_foreground_idx = if det.active_foreground_idx == Some(idx) { None } else { Some(idx) };
                self.driver.set_detector_config(det);
                self.ui.tuning_draft = self.driver.get_tuning();
            }
            Message::GameAutoBoost(idx, v) => {
                if let Some(mut p) = self.driver.game_profiles().get(idx).cloned() {
                    p.auto_boost = v;
                    self.driver.update_game_profile(idx, p);
                    self.ui.tuning_draft = self.driver.get_tuning();
                }
            }
            Message::GamePreset(idx, preset) => {
                if let Some(mut p) = self.driver.game_profiles().get(idx).cloned() {
                    p.target_preset = preset;
                    self.driver.update_game_profile(idx, p);
                    self.ui.tuning_draft = self.driver.get_tuning();
                }
            }

            Message::CompatTargetPath(v) => {
                self.ui.compat_target_path = v.to_string();
            }
            Message::CompatApply(mode) => {
                let p = std::path::PathBuf::from(self.ui.compat_target_path.trim().trim_matches('"'));
                match compat::apply_compat_profile(&p, mode) {
                    Ok(msg) => self.ui.compat_toast = Some(msg),
                    Err(err) => self.ui.compat_toast = Some(format!("Error: {}", err)),
                }
            }
            Message::CompatEnablePagefile => {
                match compat::enable_system_managed_pagefile() {
                    Ok(msg) => self.ui.compat_toast = Some(msg),
                    Err(err) => self.ui.compat_toast = Some(format!("Error: {}", err)),
                }
                self.ui.api_stack = compat::probe_api_stack_status();
            }
            Message::CompatRefreshStack => {
                self.ui.api_stack = compat::probe_api_stack_status();
                self.ui.compat_toast = Some("Refreshed live 6-API compatibility & pagefile status.".to_string());
            }

            Message::ToggleRecording => self.driver.toggle_recording(),
            Message::SaveReplay => self.driver.save_instant_replay(),
            Message::RecordResolution(v) => { self.ui.record_draft.resolution = v; self.driver.set_record_config(self.ui.record_draft.clone()); }
            Message::RecordFps(v) => { self.ui.record_draft.fps = v; self.driver.set_record_config(self.ui.record_draft.clone()); }
            Message::RecordCodec(v) => { self.ui.record_draft.codec = v; self.driver.set_record_config(self.ui.record_draft.clone()); }
            Message::RecordBitrate(v) => { self.ui.record_draft.bitrate_mbps = v as u32; self.driver.set_record_config(self.ui.record_draft.clone()); }
            Message::RecordAudio(v) => { self.ui.record_draft.audio = v; self.driver.set_record_config(self.ui.record_draft.clone()); }
            Message::RecordReplay(v) => { self.ui.record_draft.instant_replay = v; self.driver.set_record_config(self.ui.record_draft.clone()); }
            Message::RecordReplaySeconds(v) => { self.ui.record_draft.replay_seconds = v; self.driver.set_record_config(self.ui.record_draft.clone()); }
            Message::DeleteClip(idx) => self.driver.delete_clip(idx),

            Message::OverlayEnabled(v) => { self.ui.overlay_draft.enabled = v; self.driver.set_overlay_config(self.ui.overlay_draft.clone()); }
            Message::OverlayPosition(v) => { self.ui.overlay_draft.position = v; self.driver.set_overlay_config(self.ui.overlay_draft.clone()); }
            Message::OverlayLayout(v) => { self.ui.overlay_draft.layout = v; self.driver.set_overlay_config(self.ui.overlay_draft.clone()); }
            Message::OverlayOpacity(v) => { self.ui.overlay_draft.opacity_pct = v as u32; self.driver.set_overlay_config(self.ui.overlay_draft.clone()); }
            Message::OverlayMetric(name, v) => {
                match name {
                    "fps" => self.ui.overlay_draft.show_fps = v,
                    "1pct" => self.ui.overlay_draft.show_1pct_low = v,
                    "frametime" => self.ui.overlay_draft.show_frametime_graph = v,
                    "load" => self.ui.overlay_draft.show_gpu_load = v,
                    "clock" => self.ui.overlay_draft.show_clock = v,
                    "temp" => self.ui.overlay_draft.show_temp = v,
                    "power" => self.ui.overlay_draft.show_power = v,
                    _ => {}
                }
                self.driver.set_overlay_config(self.ui.overlay_draft.clone());
            }
        }
    }

    fn view(&self, _input: &(), context: &mut ViewContext<Self>) -> View {
        // Tick telemetry on each view pass (keeps UI live; cheap simulation).
        // Note: real tick would be timer-driven; for UI-first this is fine.
        let _ = context;

        let content = ui::render(&self.ui, self.driver.as_ref(), context);

        let nav = NavigationView::new()
            .pane_display_mode(NavigationViewPaneDisplayMode::Top)
            .is_back_button_visible(NavigationViewBackButtonVisible::Collapsed)
            .is_settings_visible(false)
            .is_pane_toggle_button_visible(false)
            .always_show_header(false)
            .on_selected_tag_changed(context.callback(|tag: Option<Rc<str>>| {
                Message::Navigate(tag.map(|t| t.to_string()).unwrap_or_else(|| "home".to_string()))
            }))
            .keyed_menu_items(vec![
                nav_item("home", "Home", Symbol::Home, self.ui.active_tab == ActiveTab::Home),
                nav_item("games", "Games", Symbol::Library, self.ui.active_tab == ActiveTab::Games),
                nav_item("tuning", "Tuning", Symbol::Repair, self.ui.active_tab == ActiveTab::Tuning),
                nav_item("record", "Record", Symbol::Video, self.ui.active_tab == ActiveTab::Record),
                nav_item("overlay", "Overlay", Symbol::ViewAll, self.ui.active_tab == ActiveTab::Overlay),
                nav_item("about", "About", Symbol::ContactInfo, self.ui.active_tab == ActiveTab::About),
            ])
            .content(Grid::new().keyed_children([keyed(self.ui.active_tab.tag().to_string(), content)]));

        context.window_title("RMax");
        context.window_visuals(
            WindowVisuals::new()
                .theme(WindowTheme::Dark)
                .backdrop(SystemBackdrop::Mica)
                .client_size(1280.0, 820.0),
        );

        Grid::new()
            .rows([GridLength::Star(1.0)])
            .children((nav,))
            .into()
    }
}

fn nav_item(tag: &str, label: &str, icon: Symbol, selected: bool) -> KeyedView {
    KeyedView::new(
        tag.to_string(),
        NavigationViewItem::new()
            .tag(tag)
            .is_selected(selected)
            .selects_on_invoked(true)
            .content(label)
            .icon(icon),
    )
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() >= 2 && args[1] == "--compat-status" {
        let st = compat::probe_api_stack_status();
        println!(
            "D3D11={} D3D9EX={} VULKAN={} OPENGL={} OPENCL={} CACHE_MB={:.2} DXVK={} VKD3D={} PAGEFILE={} ({})",
            st.d3d11_wddm, st.d3d9ex_wddm, st.vulkan_panvk, st.opengl_zink, st.opencl_clvk,
            st.shader_cache_mb, st.dxvk_bundled, st.vkd3d_bundled, st.pagefile_managed, st.pagefile_detail
        );
        return;
    }
    if args.len() >= 4 && args[1] == "--compat-apply" {
        let mode = match args[2].to_ascii_lowercase().as_str() {
            "dxvk" => compat::CompatMode::Dxvk,
            "vkd3d" | "vkd3d-proton" | "dx12" => compat::CompatMode::Vkd3dProton,
            "all" | "allin" | "all-in" => compat::CompatMode::AllIn,
            "native" | "wddm" | "restore" => compat::CompatMode::NativeWddm,
            other => {
                eprintln!("Unknown mode '{}'. Use: dxvk | vkd3d | all | native", other);
                std::process::exit(2);
            }
        };
        let p = std::path::PathBuf::from(&args[3]);
        match compat::apply_compat_profile(&p, mode) {
            Ok(msg) => {
                println!("{}", msg);
                return;
            }
            Err(err) => {
                eprintln!("ERROR: {}", err);
                std::process::exit(1);
            }
        }
    }
    if args.len() >= 3 && args[1] == "--snapshot" {
        let out_path = std::path::PathBuf::from(&args[2]);
        let w = args.get(3).and_then(|s| s.parse::<u32>().ok()).unwrap_or(1920);
        let h = args.get(4).and_then(|s| s.parse::<u32>().ok()).unwrap_or(1200);
        let Some(mut drv) = MaliWddmDriver::open() else {
            eprintln!("ERROR: Failed to open MaliControl.dll session");
            std::process::exit(2);
        };
        match drv.cli_capture_snapshot(&out_path, w, h) {
            Ok(msg) => {
                println!("{}", msg);
                return;
            }
            Err(err) => {
                eprintln!("ERROR: {}", err);
                std::process::exit(1);
            }
        }
    }
    if args.len() >= 4 && args[1] == "--record" {
        let out_path = std::path::PathBuf::from(&args[2]);
        let secs = args[3].parse::<u32>().unwrap_or(4);
        let w = args.get(4).and_then(|s| s.parse::<u32>().ok()).unwrap_or(1920);
        let h = args.get(5).and_then(|s| s.parse::<u32>().ok()).unwrap_or(1200);
        let fps = args.get(6).and_then(|s| s.parse::<u32>().ok()).unwrap_or(30);
        let audio = match args.get(7).map(|s| s.to_ascii_lowercase()).as_deref() {
            Some("muted") | Some("none") => AudioSource::Muted,
            Some("both") | Some("mic") => AudioSource::SystemAndMic,
            _ => AudioSource::SystemOnly,
        };
        let Some(mut drv) = MaliWddmDriver::open() else {
            eprintln!("ERROR: Failed to open MaliControl.dll session");
            std::process::exit(2);
        };
        match drv.cli_record_mp4(&out_path, secs, w, h, fps, audio) {
            Ok(msg) => {
                println!("{}", msg);
                return;
            }
            Err(err) => {
                eprintln!("ERROR: {}", err);
                std::process::exit(1);
            }
        }
    }
    App::run_component::<RMaxApp>(()).unwrap();
}


