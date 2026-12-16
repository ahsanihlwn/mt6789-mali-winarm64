use super::*;

pub struct DummyMaliG57Driver {
    identity: GpuIdentity,
    telemetry: GpuTelemetry,
    tuning: TuningConfig,
    base_tuning: TuningConfig,
    record: RecordConfig,
    overlay: OverlayConfig,
    detector: GameDetectorConfig,
    games: Vec<GameProfile>,
    opp_points: Vec<(u32, u32)>,
    recording_active: bool,
    recording_elapsed: f32,
    clips: Vec<CaptureClip>,
    sim_time: f32,
}

impl DummyMaliG57Driver {
    pub fn new() -> Self {
        let mut util_history = Vec::with_capacity(64);
        let mut frametime_history = Vec::with_capacity(64);
        for i in 0..64 {
            let t = i as f32 * 0.18;
            let u = (62.0 + (t * 0.9).sin() * 14.0 + (t * 2.3).cos() * 5.0).clamp(18.0, 96.0);
            let ft = (15.4 + (t * 0.7).cos() * 2.2 + (t * 1.9).sin() * 0.9).clamp(11.0, 24.0);
            util_history.push(u);
            frametime_history.push(ft);
        }

        let base_tuning = Self::preset_config(TuningPreset::Balanced);
        let games: Vec<GameProfile> = Vec::new();

        let mut driver = Self {
            identity: GpuIdentity {
                model: "ARM Mali-G57 MC3".to_string(),
                architecture: "Valhall Gen 2".to_string(),
                driver_interface: "mali_kbase r41p0 (Dummy)".to_string(),
                api_support: "Vulkan 1.3 Â· OpenGL ES 3.2".to_string(),
                device_node: "/dev/mali0".to_string(),
                is_dummy: true,
            },
            telemetry: GpuTelemetry {
                utilization_pct: 68.0,
                core_clock_mhz: 850,
                temp_celsius: 54.2,
                power_watts: 3.4,
                mem_bandwidth_gbs: 14.2,
                fps: 61.0,
                frame_time_ms: 16.4,
                util_history,
                frametime_history,
            },
            tuning: base_tuning.clone(),
            base_tuning,
            record: RecordConfig {
                resolution: "1080p".to_string(),
                fps: 60,
                codec: VideoCodec::H265,
                bitrate_mbps: 24,
                audio: AudioSource::SystemAndMic,
                instant_replay: true,
                replay_seconds: 30,
                output_dir: "~/Videos/RMax".to_string(),
            },
            overlay: OverlayConfig {
                enabled: true,
                position: OverlayPosition::TopLeft,
                layout: OverlayLayout::CompactRow,
                opacity_pct: 82,
                scale_pct: 100,
                show_fps: true,
                show_1pct_low: true,
                show_frametime_graph: true,
                show_gpu_load: true,
                show_clock: true,
                show_temp: true,
                show_power: false,
            },
            detector: GameDetectorConfig {
                enabled: true,
                method: DetectionMethod::Hybrid,
                active_foreground_idx: Some(0),
            },
            games,
            opp_points: vec![
                (300, 650),
                (450, 700),
                (600, 760),
                (750, 825),
                (850, 880),
                (950, 945),
                (1050, 1010),
            ],
            recording_active: false,
            recording_elapsed: 0.0,
            clips: vec![
                CaptureClip {
                    filename: "rmax_replay_20261208_0152.mp4".to_string(),
                    duration_label: "00:30".to_string(),
                    size_mb: 88.4,
                    spec_label: "1080p Â· 60 FPS Â· H.265".to_string(),
                },
                CaptureClip {
                    filename: "rmax_capture_20261208_0124.mp4".to_string(),
                    duration_label: "02:14".to_string(),
                    size_mb: 394.2,
                    spec_label: "1080p Â· 60 FPS Â· H.265".to_string(),
                },
            ],
            sim_time: 0.0,
        };
        driver.sync_boost_state();
        driver
    }

    fn sync_boost_state(&mut self) {
        if self.detector.enabled {
            if let Some(idx) = self.detector.active_foreground_idx {
                if let Some(game) = self.games.get(idx) {
                    if game.auto_boost {
                        self.tuning = Self::preset_config(game.target_preset);
                        return;
                    }
                }
            }
        }
        self.tuning = self.base_tuning.clone();
    }

    pub fn preset_config(preset: TuningPreset) -> TuningConfig {
        match preset {
            TuningPreset::Silent => TuningConfig {
                preset,
                min_clock_mhz: 300,
                max_clock_mhz: 600,
                voltage_offset_mv: -35,
                thermal_limit_c: 70,
                power_cap_watts: 2.5,
                governor: DevfreqGovernor::Powersave,
                core_mask: [true, true, false],
            },
            TuningPreset::Balanced => TuningConfig {
                preset,
                min_clock_mhz: 300,
                max_clock_mhz: 850,
                voltage_offset_mv: 0,
                thermal_limit_c: 80,
                power_cap_watts: 4.0,
                governor: DevfreqGovernor::SimpleOndemand,
                core_mask: [true, true, true],
            },
            TuningPreset::Performance => TuningConfig {
                preset,
                min_clock_mhz: 600,
                max_clock_mhz: 1050,
                voltage_offset_mv: 10,
                thermal_limit_c: 90,
                power_cap_watts: 5.5,
                governor: DevfreqGovernor::Performance,
                core_mask: [true, true, true],
            },
            TuningPreset::Undervolt => TuningConfig {
                preset,
                min_clock_mhz: 300,
                max_clock_mhz: 850,
                voltage_offset_mv: -55,
                thermal_limit_c: 78,
                power_cap_watts: 3.2,
                governor: DevfreqGovernor::SimpleOndemand,
                core_mask: [true, true, true],
            },
            TuningPreset::Custom => Self::preset_config(TuningPreset::Balanced),
        }
    }
}

impl GpuDriver for DummyMaliG57Driver {
    fn tick(&mut self, dt_secs: f32) {
        self.sim_time += dt_secs;
        let t = self.sim_time;

        let active_cores = self.tuning.core_mask.iter().filter(|&&c| c).count().max(1) as f32;
        let clock_ratio = (self.tuning.max_clock_mhz as f32 / 850.0).clamp(0.4, 1.3);

        let util = (64.0 + (t * 0.9).sin() * 14.0 + (t * 2.1).cos() * 5.0).clamp(15.0, 99.0);
        let clock = (self.tuning.min_clock_mhz as f32
            + (self.tuning.max_clock_mhz.saturating_sub(self.tuning.min_clock_mhz)) as f32
                * (util / 100.0)) as u32;
        let volt_factor = 1.0 + (self.tuning.voltage_offset_mv as f32 / 1000.0);
        let power = (1.1 + 2.4 * (util / 100.0) * clock_ratio * (active_cores / 3.0) * volt_factor)
            .min(self.tuning.power_cap_watts);
        let target_temp = (36.0 + power * 5.4).min(self.tuning.thermal_limit_c as f32);
        let temp = self.telemetry.temp_celsius
            + (target_temp - self.telemetry.temp_celsius) * (dt_secs * 1.4).min(1.0);
        let fps = (58.0 * clock_ratio * (active_cores / 3.0) + (t * 1.3).cos() * 3.5)
            .clamp(24.0, 120.0);
        let ft = 1000.0 / fps;

        self.telemetry.utilization_pct = util;
        self.telemetry.core_clock_mhz = clock;
        self.telemetry.power_watts = power;
        self.telemetry.temp_celsius = temp;
        self.telemetry.mem_bandwidth_gbs =
            (7.0 + (util / 100.0) * 10.5 * clock_ratio).clamp(4.0, 24.0);
        self.telemetry.fps = fps;
        self.telemetry.frame_time_ms = ft;

        if self.telemetry.util_history.len() >= 64 {
            self.telemetry.util_history.remove(0);
        }
        self.telemetry.util_history.push(util);

        if self.telemetry.frametime_history.len() >= 64 {
            self.telemetry.frametime_history.remove(0);
        }
        self.telemetry.frametime_history.push(ft);

        if self.recording_active {
            self.recording_elapsed += dt_secs;
        }
    }

    fn identity(&self) -> &GpuIdentity {
        &self.identity
    }

    fn telemetry(&self) -> &GpuTelemetry {
        &self.telemetry
    }

    fn get_tuning(&self) -> TuningConfig {
        self.tuning.clone()
    }

    fn apply_tuning(&mut self, cfg: TuningConfig) {
        self.base_tuning = cfg.clone();
        self.tuning = cfg;
    }

    fn preset_config(&self, preset: TuningPreset) -> TuningConfig {
        Self::preset_config(preset)
    }

    fn clock_bounds_mhz(&self) -> (u32, u32) {
        (300, 1050)
    }

    fn opp_table(&self) -> &[(u32, u32)] {
        &self.opp_points
    }

    fn get_record_config(&self) -> RecordConfig {
        self.record.clone()
    }

    fn set_record_config(&mut self, cfg: RecordConfig) {
        self.record = cfg;
    }

    fn is_recording(&self) -> bool {
        self.recording_active
    }

    fn recording_elapsed_secs(&self) -> f32 {
        self.recording_elapsed
    }

    fn toggle_recording(&mut self) {
        if self.recording_active {
            let secs = self.recording_elapsed.max(1.0) as u32;
            let mins = secs / 60;
            let rem = secs % 60;
            let est_mb = (self.record.bitrate_mbps as f32 / 8.0) * (secs as f32);
            self.clips.insert(
                0,
                CaptureClip {
                    filename: format!("rmax_rec_{:02}m{:02}s.mp4", mins, rem),
                    duration_label: format!("{:02}:{:02}", mins, rem),
                    size_mb: est_mb.max(1.2),
                    spec_label: format!(
                        "{} Â· {} FPS Â· {}",
                        self.record.resolution,
                        self.record.fps,
                        self.record.codec.label()
                    ),
                },
            );
            self.recording_active = false;
            self.recording_elapsed = 0.0;
        } else {
            self.recording_active = true;
            self.recording_elapsed = 0.0;
        }
    }

    fn save_instant_replay(&mut self) {
        let secs = self.record.replay_seconds;
        let est_mb = (self.record.bitrate_mbps as f32 / 8.0) * (secs as f32);
        self.clips.insert(
            0,
            CaptureClip {
                filename: format!("rmax_replay_{}s.mp4", secs),
                duration_label: format!("00:{:02}", secs),
                size_mb: est_mb,
                spec_label: format!(
                    "{} Â· {} FPS Â· {}",
                    self.record.resolution,
                    self.record.fps,
                    self.record.codec.label()
                ),
            },
        );
    }

    fn recent_clips(&self) -> &[CaptureClip] {
        &self.clips
    }

    fn delete_clip(&mut self, idx: usize) {
        if idx < self.clips.len() {
            self.clips.remove(idx);
        }
    }

    fn get_overlay_config(&self) -> OverlayConfig {
        self.overlay.clone()
    }

    fn set_overlay_config(&mut self, cfg: OverlayConfig) {
        self.overlay = cfg;
    }

    fn get_detector_config(&self) -> GameDetectorConfig {
        self.detector.clone()
    }

    fn set_detector_config(&mut self, cfg: GameDetectorConfig) {
        self.detector = cfg;
        self.sync_boost_state();
    }

    fn game_profiles(&self) -> &[GameProfile] {
        &self.games
    }

    fn update_game_profile(&mut self, idx: usize, profile: GameProfile) {
        if let Some(slot) = self.games.get_mut(idx) {
            *slot = profile;
            self.sync_boost_state();
        }
    }

    fn add_game_profile(&mut self, profile: GameProfile) {
        self.games.push(profile);
    }

    fn remove_game_profile(&mut self, idx: usize) {
        if idx < self.games.len() {
            self.games.remove(idx);
            if let Some(active) = self.detector.active_foreground_idx {
                if active == idx {
                    self.detector.active_foreground_idx = None;
                } else if active > idx {
                    self.detector.active_foreground_idx = Some(active - 1);
                }
            }
            self.sync_boost_state();
        }
    }
}

