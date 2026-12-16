use crate::driver::{AudioSource, GpuDriver, VideoCodec};
use crate::theme;
use crate::ui::UiState;
use eframe::egui::{self, RichText};

/// RECORD: Video capture controls, encoder settings, instant replay, and recent clips.
pub fn show(ui: &mut egui::Ui, state: &mut UiState, driver: &mut dyn GpuDriver) {
    // 1. Primary Capture Action Strip
    theme::card_frame().show(ui, |ui| {
        ui.horizontal(|ui| {
            let is_rec = driver.is_recording();
            let rec_label = if is_rec {
                "■ Stop Recording"
            } else {
                "● Start Recording"
            };
            if theme::flat_button(ui, rec_label, true).clicked() {
                driver.toggle_recording();
            }

            if theme::flat_button(
                ui,
                &format!("Save Replay ({}s)", state.record_draft.replay_seconds),
                false,
            )
            .clicked()
            {
                driver.save_instant_replay();
            }

            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                theme::tile_frame().show(ui, |ui| {
                    ui.label(
                        RichText::new(format!("Output  ·  {}", state.record_draft.output_dir))
                            .color(theme::TEXT_SECONDARY)
                            .size(12.0),
                    );
                });
            });
        });
    });

    ui.add_space(16.0);

    // 2. Encoder & Instant Replay Settings
    ui.columns(2, |cols| {
        theme::card_frame().show(&mut cols[0], |ui| {
            theme::section_label(ui, "Video Encoding");
            ui.add_space(12.0);

            let mut changed = false;

            ui.label(RichText::new("Resolution").color(theme::TEXT_SECONDARY).size(12.0));
            ui.horizontal(|ui| {
                for res in ["720p", "1080p", "1440p", "Native"] {
                    let active = state.record_draft.resolution == res;
                    if theme::flat_button(ui, res, active).clicked() {
                        state.record_draft.resolution = res.to_string();
                        changed = true;
                    }
                }
            });

            ui.add_space(10.0);
            ui.label(RichText::new("Frame Rate").color(theme::TEXT_SECONDARY).size(12.0));
            ui.horizontal(|ui| {
                for fps in [30u32, 60, 90, 120] {
                    let active = state.record_draft.fps == fps;
                    if theme::flat_button(ui, &format!("{} FPS", fps), active).clicked() {
                        state.record_draft.fps = fps;
                        changed = true;
                    }
                }
            });

            ui.add_space(10.0);
            ui.label(RichText::new("Codec").color(theme::TEXT_SECONDARY).size(12.0));
            ui.horizontal(|ui| {
                for codec in [VideoCodec::H264, VideoCodec::H265, VideoCodec::Av1] {
                    let active = state.record_draft.codec == codec;
                    if theme::flat_button(ui, codec.label(), active).clicked() {
                        state.record_draft.codec = codec;
                        changed = true;
                    }
                }
            });

            ui.add_space(10.0);
            ui.label(
                RichText::new(format!("Video Bitrate · {} Mbps", state.record_draft.bitrate_mbps))
                    .color(theme::TEXT_PRIMARY)
                    .size(13.0),
            );
            if ui
                .add(
                    egui::Slider::new(&mut state.record_draft.bitrate_mbps, 8..=50)
                        .show_value(false),
                )
                .changed()
            {
                changed = true;
            }

            if changed {
                driver.set_record_config(state.record_draft.clone());
            }
        });

        theme::card_frame().show(&mut cols[1], |ui| {
            theme::section_label(ui, "Audio, Replay Buffer & Hotkeys");
            ui.add_space(12.0);

            let mut changed = false;

            ui.label(RichText::new("Audio Source").color(theme::TEXT_SECONDARY).size(12.0));
            ui.horizontal(|ui| {
                for src in [
                    AudioSource::SystemAndMic,
                    AudioSource::SystemOnly,
                    AudioSource::Muted,
                ] {
                    let active = state.record_draft.audio == src;
                    if theme::flat_button(ui, src.label(), active).clicked() {
                        state.record_draft.audio = src;
                        changed = true;
                    }
                }
            });

            ui.add_space(12.0);
            ui.horizontal(|ui| {
                ui.label(
                    RichText::new("Instant Replay Buffer")
                        .color(theme::TEXT_PRIMARY)
                        .size(13.0)
                        ,
                );
                ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                    if theme::flat_toggle(ui, &mut state.record_draft.instant_replay).changed() {
                        changed = true;
                    }
                });
            });

            ui.add_space(8.0);
            ui.horizontal(|ui| {
                for secs in [15u32, 30, 60] {
                    let active = state.record_draft.replay_seconds == secs;
                    if theme::flat_button(ui, &format!("{}s", secs), active).clicked() {
                        state.record_draft.replay_seconds = secs;
                        changed = true;
                    }
                }
            });

            ui.add_space(14.0);
            theme::section_label(ui, "Capture Hotkeys");
            ui.add_space(6.0);
            for (action, key) in [
                ("Toggle Recording", "Alt + R"),
                ("Save Instant Replay", "Alt + S"),
                ("Mute Microphone", "Alt + M"),
            ] {
                theme::tile_frame().show(ui, |ui| {
                    ui.horizontal(|ui| {
                        ui.label(RichText::new(action).color(theme::TEXT_SECONDARY).size(12.5));
                        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                            ui.label(
                                RichText::new(key)
                                    .color(theme::TEXT_PRIMARY)
                                    
                                    .size(12.0),
                            );
                        });
                    });
                });
                ui.add_space(6.0);
            }

            if changed {
                driver.set_record_config(state.record_draft.clone());
            }
        });
    });

    ui.add_space(16.0);

    // 3. Recent Captures List (alternating tonal rows, zero borders)
    theme::card_frame().show(ui, |ui| {
        theme::section_label(ui, "Recent Captures");
        ui.add_space(10.0);

        let mut delete_idx = None;
        for (i, clip) in driver.recent_clips().iter().enumerate() {
            theme::tile_frame().show(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.vertical(|ui| {
                        ui.label(
                            RichText::new(&clip.filename)
                                .color(theme::TEXT_PRIMARY)
                                
                                .size(13.0),
                        );
                        ui.label(
                            RichText::new(format!(
                                "{}  ·  {}  ·  {:.1} MB",
                                clip.spec_label, clip.duration_label, clip.size_mb
                            ))
                            .color(theme::TEXT_MUTED)
                            .size(11.5),
                        );
                    });
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if theme::flat_button(ui, "Delete", false).clicked() {
                            delete_idx = Some(i);
                        }
                    });
                });
            });
            ui.add_space(8.0);
        }
        if let Some(idx) = delete_idx {
            driver.delete_clip(idx);
        }
    });
}
