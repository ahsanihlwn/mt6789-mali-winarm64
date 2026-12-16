use crate::driver::{DetectionMethod, GameProfile, GpuDriver, TuningPreset};
use crate::theme;
use crate::ui::UiState;
use eframe::egui::{self, RichText};

/// GAMES: Game Detector + Per-Game Auto-Boost Profile management.
pub fn show(ui: &mut egui::Ui, state: &mut UiState, driver: &mut dyn GpuDriver) {
    let mut det = driver.get_detector_config();
    let mut det_changed = false;

    // 1. Auto-Boost Engine & Detection Mode
    theme::card_frame().show(ui, |ui| {
        ui.horizontal(|ui| {
            ui.vertical(|ui| {
                theme::section_label(ui, "Game Detector & Auto-Boost Engine");
                ui.label(
                    RichText::new(
                        "Automatically applies per-game tuning & devfreq governor when a registered process enters foreground.",
                    )
                    .color(theme::TEXT_SECONDARY)
                    .size(12.5),
                );
            });
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if theme::flat_toggle(ui, &mut det.enabled).changed() {
                    det_changed = true;
                }
                let status = if det.enabled { "Engine Active" } else { "Engine Paused" };
                let col = if det.enabled {
                    theme::ACCENT_EMERALD
                } else {
                    theme::TEXT_MUTED
                };
                ui.label(RichText::new(status).color(col).size(12.5));
            });
        });

        ui.add_space(12.0);
        theme::section_label(ui, "Detection Hook");
        ui.add_space(6.0);
        ui.horizontal(|ui| {
            for method in [
                DetectionMethod::ProcessWatcher,
                DetectionMethod::VulkanSwapchainLayer,
                DetectionMethod::Hybrid,
            ] {
                let active = det.method == method;
                if theme::flat_button(ui, method.label(), active).clicked() {
                    det.method = method;
                    det_changed = true;
                }
            }
        });
    });

    if det_changed {
        driver.set_detector_config(det.clone());
        state.tuning_draft = driver.get_tuning();
    }

    ui.add_space(16.0);

    // 2. Quick Add Game Form
    theme::card_frame().show(ui, |ui| {
        theme::section_label(ui, "Register Game / Binary");
        ui.add_space(8.0);
        ui.horizontal(|ui| {
            ui.add(
                egui::TextEdit::singleline(&mut state.new_game_title)
                    .hint_text("Game title (e.g. Honkai: Star Rail)")
                    .desired_width(240.0),
            );
            ui.add(
                egui::TextEdit::singleline(&mut state.new_game_exec)
                    .hint_text("Package or binary (e.g. com.hoyoverse.hkrpg)")
                    .desired_width(300.0),
            );
            if theme::flat_button(ui, "+ Add Profile", true).clicked() {
                if !state.new_game_title.trim().is_empty() && !state.new_game_exec.trim().is_empty() {
                    driver.add_game_profile(GameProfile {
                        title: state.new_game_title.trim().to_string(),
                        executable_or_pkg: state.new_game_exec.trim().to_string(),
                        target_preset: TuningPreset::Performance,
                        force_overlay: true,
                        auto_boost: true,
                    });
                    state.new_game_title.clear();
                    state.new_game_exec.clear();
                }
            }
        });
    });

    ui.add_space(16.0);

    // 3. Registered Game Profiles + Dummy Foreground Simulation
    theme::card_frame().show(ui, |ui| {
        theme::section_label(ui, "Registered Game Profiles");
        ui.add_space(10.0);

        let profiles = driver.game_profiles().to_vec();
        let mut remove_idx = None;

        for (idx, mut prof) in profiles.into_iter().enumerate() {
            let is_fg = det.active_foreground_idx == Some(idx);
            let is_boosting = det.enabled && is_fg && prof.auto_boost;

            theme::tile_frame().show(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.vertical(|ui| {
                        ui.horizontal(|ui| {
                            ui.label(
                                RichText::new(&prof.title)
                                    .color(theme::TEXT_PRIMARY)
                                    .size(14.0),
                            );
                            if is_boosting {
                                ui.label(
                                    RichText::new("BOOSTING")
                                        .color(theme::ACCENT_EMERALD)
                                        .size(11.0),
                                );
                            } else if is_fg {
                                ui.label(
                                    RichText::new("FOREGROUND")
                                        .color(theme::ACCENT_AMBER)
                                        .size(11.0),
                                );
                            }
                        });
                        ui.label(
                            RichText::new(&prof.executable_or_pkg)
                                .color(theme::TEXT_MUTED)
                                .size(11.5),
                        );
                    });

                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if theme::flat_button(ui, "Remove", false).clicked() {
                            remove_idx = Some(idx);
                        }

                        let fg_label = if is_fg { "Stop Sim" } else { "Sim Launch" };
                        if theme::flat_button(ui, fg_label, is_fg).clicked() {
                            let mut next_det = driver.get_detector_config();
                            next_det.active_foreground_idx = if is_fg { None } else { Some(idx) };
                            driver.set_detector_config(next_det);
                            state.tuning_draft = driver.get_tuning();
                        }

                        if theme::flat_toggle(ui, &mut prof.auto_boost).changed() {
                            driver.update_game_profile(idx, prof.clone());
                            state.tuning_draft = driver.get_tuning();
                        }

                        for preset in [TuningPreset::Performance, TuningPreset::Undervolt, TuningPreset::Balanced] {
                            let active = prof.target_preset == preset;
                            if theme::flat_button(ui, preset.label(), active).clicked() {
                                prof.target_preset = preset;
                                driver.update_game_profile(idx, prof.clone());
                                state.tuning_draft = driver.get_tuning();
                            }
                        }
                    });
                });
            });
            ui.add_space(8.0);
        }

        if let Some(idx) = remove_idx {
            driver.remove_game_profile(idx);
            state.tuning_draft = driver.get_tuning();
        }
    });
}
