pub mod dummy;
pub mod mali_wddm;
pub mod media_encoder;

use serde::{Deserialize, Serialize};

/// Static GPU hardware identity.
#[derive(Clone, Debug)]
pub struct GpuIdentity {
    pub model: String,
    pub architecture: String,
    pub driver_interface: String,
    pub api_support: String,
    pub device_node: String,
    pub is_dummy: bool,
}

/// Real-time hardware telemetry.
#[derive(Clone, Debug)]
pub struct GpuTelemetry {
    pub utilization_pct: f32,
    pub core_clock_mhz: u32,
    pub temp_celsius: f32,
    pub power_watts: f32,
    pub mem_bandwidth_gbs: f32,
    pub fps: f32,
    pub frame_time_ms: f32,
    pub util_history: Vec<f32>,
    pub frametime_history: Vec<f32>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum TuningPreset {
    Silent,
    Balanced,
    Performance,
    Undervolt,
    Custom,
}

impl TuningPreset {
    pub fn label(self) -> &'static str {
        match self {
            Self::Silent => "Silent",
            Self::Balanced => "Balanced",
            Self::Performance => "Performance",
            Self::Undervolt => "Undervolt",
            Self::Custom => "Custom",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum DevfreqGovernor {
    SimpleOndemand,
    Performance,
    Powersave,
    CoarseDemand,
}

impl DevfreqGovernor {
    pub fn label(self) -> &'static str {
        match self {
            Self::SimpleOndemand => "simple_ondemand",
            Self::Performance => "performance",
            Self::Powersave => "powersave",
            Self::CoarseDemand => "coarse_demand",
        }
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct TuningConfig {
    pub preset: TuningPreset,
    pub min_clock_mhz: u32,
    pub max_clock_mhz: u32,
    pub voltage_offset_mv: i32,
    pub thermal_limit_c: u32,
    pub power_cap_watts: f32,
    pub governor: DevfreqGovernor,
    pub core_mask: [bool; 3],
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum VideoCodec {
    H264,
    H265,
    Av1,
}

impl VideoCodec {
    pub fn label(self) -> &'static str {
        match self {
            Self::H264 => "H.264 AVC",
            Self::H265 => "H.265 HEVC",
            Self::Av1 => "AV1",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum AudioSource {
    SystemAndMic,
    SystemOnly,
    Muted,
}

impl AudioSource {
    pub fn label(self) -> &'static str {
        match self {
            Self::SystemAndMic => "System + Mic",
            Self::SystemOnly => "System Only",
            Self::Muted => "Muted",
        }
    }
}

#[derive(Clone, Debug)]
pub struct CaptureClip {
    pub filename: String,
    pub duration_label: String,
    pub size_mb: f32,
    pub spec_label: String,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct RecordConfig {
    pub resolution: String,
    pub fps: u32,
    pub codec: VideoCodec,
    pub bitrate_mbps: u32,
    pub audio: AudioSource,
    pub instant_replay: bool,
    pub replay_seconds: u32,
    pub output_dir: String,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum OverlayPosition {
    TopLeft,
    TopCenter,
    TopRight,
    MiddleLeft,
    Center,
    MiddleRight,
    BottomLeft,
    BottomCenter,
    BottomRight,
}

impl OverlayPosition {
    pub fn label(self) -> &'static str {
        match self {
            Self::TopLeft => "Top-Left",
            Self::TopCenter => "Top-Center",
            Self::TopRight => "Top-Right",
            Self::MiddleLeft => "Mid-Left",
            Self::Center => "Center",
            Self::MiddleRight => "Mid-Right",
            Self::BottomLeft => "Bottom-Left",
            Self::BottomCenter => "Bottom-Center",
            Self::BottomRight => "Bottom-Right",
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum OverlayLayout {
    CompactRow,
    VerticalStack,
    MinimalFps,
}

impl OverlayLayout {
    pub fn label(self) -> &'static str {
        match self {
            Self::CompactRow => "Compact Row",
            Self::VerticalStack => "Vertical Stack",
            Self::MinimalFps => "Minimal FPS",
        }
    }
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct OverlayConfig {
    pub enabled: bool,
    pub position: OverlayPosition,
    pub layout: OverlayLayout,
    pub opacity_pct: u32,
    pub scale_pct: u32,
    pub show_fps: bool,
    pub show_1pct_low: bool,
    pub show_frametime_graph: bool,
    pub show_gpu_load: bool,
    pub show_clock: bool,
    pub show_temp: bool,
    pub show_power: bool,
}

/// How RMax detects an active 3D game/application.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Serialize, Deserialize)]
pub enum DetectionMethod {
    ProcessWatcher,
    VulkanSwapchainLayer,
    Hybrid,
}

impl DetectionMethod {
    pub fn label(self) -> &'static str {
        match self {
            Self::ProcessWatcher => "Process Watcher (/proc)",
            Self::VulkanSwapchainLayer => "Vulkan Swapchain Layer",
            Self::Hybrid => "Hybrid (Proc + Vulkan)",
        }
    }
}

/// Per-game Auto-Boost rule.
#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct GameProfile {
    pub title: String,
    pub executable_or_pkg: String,
    pub target_preset: TuningPreset,
    pub force_overlay: bool,
    pub auto_boost: bool,
}

#[derive(Clone, Debug, PartialEq, Serialize, Deserialize)]
pub struct GameDetectorConfig {
    pub enabled: bool,
    pub method: DetectionMethod,
    pub active_foreground_idx: Option<usize>,
}

/// Hardware abstraction boundary.
pub trait GpuDriver {
    fn tick(&mut self, dt_secs: f32);
    fn identity(&self) -> &GpuIdentity;
    fn telemetry(&self) -> &GpuTelemetry;

    fn get_tuning(&self) -> TuningConfig;
    fn apply_tuning(&mut self, cfg: TuningConfig);
    fn reset_tuning(&mut self) -> TuningConfig {
        let cfg = self.preset_config(TuningPreset::Balanced);
        self.apply_tuning(cfg.clone());
        cfg
    }
    fn preset_config(&self, preset: TuningPreset) -> TuningConfig;
    fn clock_bounds_mhz(&self) -> (u32, u32);
    fn opp_table(&self) -> &[(u32, u32)];

    fn get_record_config(&self) -> RecordConfig;
    fn set_record_config(&mut self, cfg: RecordConfig);
    fn is_recording(&self) -> bool;
    fn recording_elapsed_secs(&self) -> f32;
    fn toggle_recording(&mut self);
    fn save_instant_replay(&mut self);
    fn recent_clips(&self) -> &[CaptureClip];
    fn delete_clip(&mut self, idx: usize);

    fn get_overlay_config(&self) -> OverlayConfig;
    fn set_overlay_config(&mut self, cfg: OverlayConfig);

    fn get_detector_config(&self) -> GameDetectorConfig;
    fn set_detector_config(&mut self, cfg: GameDetectorConfig);
    fn game_profiles(&self) -> &[GameProfile];
    fn update_game_profile(&mut self, idx: usize, profile: GameProfile);
    fn add_game_profile(&mut self, profile: GameProfile);
    fn remove_game_profile(&mut self, idx: usize);
}
