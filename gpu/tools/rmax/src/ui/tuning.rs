use crate::driver::dummy::DummyMaliG57Driver;
use crate::driver::{DevfreqGovernor, GpuDriver, TuningPreset};
use crate::theme;
use crate::ui::UiState;
use eframe::egui::{self, Color32, Pos2, RichText, Rounding, Stroke, Vec2};

/// TUNING: Presets, Clock/Voltage, Thermal/Power Limits, Core Mask, and OPP Curve.
/// Does not duplicate Home's static hardware identity or general telemetry cards.
pub fn show(ui: &mut egui::Ui, state: &mut UiState, driver: &mut dyn GpuDriver) {
    // 1. Preset Selector Strip
    theme::card_frame().show(ui, |ui| {
        theme::section_label(ui, "Performance Preset");
        ui.add_space(10.0);
        ui.horizontal_wrapped(|ui| {
            let presets = [
                TuningPreset::Silent,
                TuningPreset::Balanced,
                TuningPreset::Performance,
                TuningPreset::Undervolt,
                TuningPreset::Custom,
            ];
            for preset in presets {
                let active = state.tuning_draft.preset == preset;
                if theme::flat_button(ui, preset.label(), active).clicked() {
                    if preset == TuningPreset::Custom {
                        state.tuning_draft.preset = TuningPreset::Custom;
                    } else {
                        state.tuning_draft = DummyMaliG57Driver::preset_config(preset);
                    }
                }
            }
        });
    });

    ui.add_space(16.0);

    // 2. Two-column Control Grid: Frequency/Voltage (Left) & Thermal/Power/Cores (Right)
    ui.columns(2, |cols| {
        // Left: Clock & Voltage
        theme::card_frame().show(&mut cols[0], |ui| {
            theme::section_label(ui, "Frequency & Voltage");
            ui.add_space(12.0);

            let mut changed = false;

            ui.label(
                RichText::new(format!("Min Core Clock · {} MHz", state.tuning_draft.min_clock_mhz))
                    .color(theme::TEXT_PRIMARY)
                    .size(13.0),
            );
            if ui
                .add(egui::Slider::new(&mut state.tuning_draft.min_clock_mhz, 300..=750).show_value(false))
                .changed()
            {
                if state.tuning_draft.min_clock_mhz > state.tuning_draft.max_clock_mhz {
                    state.tuning_draft.max_clock_mhz = state.tuning_draft.min_clock_mhz;
                }
                changed = true;
            }

            ui.add_space(10.0);
            ui.label(
                RichText::new(format!("Max Core Clock · {} MHz", state.tuning_draft.max_clock_mhz))
                    .color(theme::TEXT_PRIMARY)
                    .size(13.0),
            );
            if ui
                .add(egui::Slider::new(&mut state.tuning_draft.max_clock_mhz, 450..=1050).show_value(false))
                .changed()
            {
                if state.tuning_draft.max_clock_mhz < state.tuning_draft.min_clock_mhz {
                    state.tuning_draft.min_clock_mhz = state.tuning_draft.max_clock_mhz;
                }
                changed = true;
            }

            ui.add_space(10.0);
            ui.label(
                RichText::new(format!(
                    "Voltage Offset · {:+} mV",
                    state.tuning_draft.voltage_offset_mv
                ))
                .color(theme::ACCENT_EMERALD)
                .size(13.0),
            );
            if ui
                .add(
                    egui::Slider::new(&mut state.tuning_draft.voltage_offset_mv, -75..=25)
                        .show_value(false),
                )
                .changed()
            {
                changed = true;
            }

            ui.add_space(14.0);
            theme::section_label(ui, "Devfreq Governor");
            ui.add_space(6.0);
            ui.horizontal_wrapped(|ui| {
                let govs = [
                    DevfreqGovernor::SimpleOndemand,
                    DevfreqGovernor::Performance,
                    DevfreqGovernor::Powersave,
                    DevfreqGovernor::CoarseDemand,
                ];
                for gov in govs {
                    let selected = state.tuning_draft.governor == gov;
                    if theme::flat_button(ui, gov.label(), selected).clicked() {
                        state.tuning_draft.governor = gov;
                        changed = true;
                    }
                }
            });

            if changed {
                state.tuning_draft.preset = TuningPreset::Custom;
            }
        });

        // Right: Thermal, Power & Shader Core Mask
        theme::card_frame().show(&mut cols[1], |ui| {
            theme::section_label(ui, "Thermal & Power Ceiling");
            ui.add_space(12.0);

            let mut changed = false;

            ui.label(
                RichText::new(format!(
                    "Thermal Throttle Target · {} °C",
                    state.tuning_draft.thermal_limit_c
                ))
                .color(theme::ACCENT_AMBER)
                .size(13.0),
            );
            if ui
                .add(
                    egui::Slider::new(&mut state.tuning_draft.thermal_limit_c, 65..=95)
                        .show_value(false),
                )
                .changed()
            {
                changed = true;
            }

            ui.add_space(10.0);
            ui.label(
                RichText::new(format!("Power Budget Cap · {:.1} W", state.tuning_draft.power_cap_watts))
                    .color(theme::TEXT_PRIMARY)
                    .size(13.0),
            );
            if ui
                .add(
                    egui::Slider::new(&mut state.tuning_draft.power_cap_watts, 2.0..=6.0)
                        .step_by(0.1)
                        .show_value(false),
                )
                .changed()
            {
                changed = true;
            }

            ui.add_space(14.0);
            theme::section_label(ui, "Shader Core Mask (Valhall MC3)");
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                for idx in 0..3 {
                    let active = state.tuning_draft.core_mask[idx];
                    if theme::flat_button(ui, &format!("Core MC{}", idx + 1), active).clicked() {
                        let enabled_count =
                            state.tuning_draft.core_mask.iter().filter(|&&c| c).count();
                        if !active || enabled_count > 1 {
                            state.tuning_draft.core_mask[idx] = !active;
                            changed = true;
                        }
                    }
                }
            });

            if changed {
                state.tuning_draft.preset = TuningPreset::Custom;
            }
        });
    });

    ui.add_space(16.0);

    // 3. OPP Frequency / Voltage Curve (borderless visualization)
    theme::card_frame().show(ui, |ui| {
        theme::section_label(ui, "OPP Frequency–Voltage Curve (Adjusted)");
        ui.add_space(10.0);

        let opp = driver.opp_table();
        let (rect, _) = ui.allocate_exact_size(
            Vec2::new(ui.available_width(), 125.0),
            egui::Sense::hover(),
        );
        let painter = ui.painter();
        painter.rect_filled(rect, Rounding::same(8.0), theme::SURFACE_2);

        let inner = rect.shrink(18.0);
        let offset = state.tuning_draft.voltage_offset_mv;
        let pts: Vec<Pos2> = opp
            .iter()
            .enumerate()
            .map(|(i, &(_mhz, mv))| {
                let x = inner.left() + (i as f32 / (opp.len() - 1) as f32) * inner.width();
                let adj_mv = (mv as i32 + offset).clamp(550, 1100) as f32;
                let y = inner.bottom() - ((adj_mv - 550.0) / 550.0) * inner.height();
                Pos2::new(x, y)
            })
            .collect();

        painter.add(egui::Shape::line(pts.clone(), Stroke::new(2.5, theme::ACCENT_RED)));
        for (i, p) in pts.iter().enumerate() {
            let (mhz, mv) = opp[i];
            let active = mhz >= state.tuning_draft.min_clock_mhz
                && mhz <= state.tuning_draft.max_clock_mhz;
            let dot_col = if active {
                theme::ACCENT_RED
            } else {
                theme::TEXT_MUTED
            };
            painter.circle_filled(*p, 4.5, dot_col);
            painter.text(
                Pos2::new(p.x, inner.bottom() + 8.0),
                egui::Align2::CENTER_CENTER,
                format!("{}MHz", mhz),
                egui::FontId::proportional(10.0),
                theme::TEXT_MUTED,
            );
            painter.text(
                Pos2::new(p.x, p.y - 12.0),
                egui::Align2::CENTER_CENTER,
                format!("{}mV", mv as i32 + offset),
                egui::FontId::proportional(10.0),
                theme::TEXT_SECONDARY,
            );
        }
    });

    ui.add_space(16.0);

    // 4. Bottom Action Bar
    ui.horizontal(|ui| {
        if let Some(msg) = &state.status_toast {
            ui.label(RichText::new(msg).color(theme::ACCENT_EMERALD).size(12.5));
        }
        ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
            if theme::flat_button(ui, "Apply Tuning", true).clicked() {
                driver.apply_tuning(state.tuning_draft.clone());
                state.status_toast = Some("Tuning profile committed to driver stub.".to_string());
            }
            if theme::flat_button(ui, "Reset Defaults", false).clicked() {
                state.tuning_draft = DummyMaliG57Driver::preset_config(TuningPreset::Balanced);
                driver.apply_tuning(state.tuning_draft.clone());
                state.status_toast = Some("Restored Balanced defaults.".to_string());
            }
        });
    });
}
