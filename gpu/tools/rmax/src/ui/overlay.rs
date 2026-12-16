use crate::driver::{GpuDriver, OverlayLayout, OverlayPosition};
use crate::theme;
use crate::ui::UiState;
use eframe::egui::{self, Color32, Pos2, Rect, RichText, Rounding, Vec2};

/// OVERLAY: In-game FPS & Telemetry HUD configuration + clean borderless preview (no side red bar).
pub fn show(ui: &mut egui::Ui, state: &mut UiState, driver: &mut dyn GpuDriver) {
    let mut changed = false;

    theme::card_frame().show(ui, |ui| {
        ui.horizontal(|ui| {
            ui.vertical(|ui| {
                theme::section_label(ui, "In-Game FPS & Telemetry HUD");
                ui.label(
                    RichText::new("Toggle HUD inside Vulkan / OpenGL ES apps with Alt + O")
                        .color(theme::TEXT_SECONDARY)
                        .size(12.5),
                );
            });
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if theme::flat_toggle(ui, &mut state.overlay_draft.enabled).changed() {
                    changed = true;
                }
                let lbl = if state.overlay_draft.enabled {
                    "Overlay Active"
                } else {
                    "Overlay Off"
                };
                ui.label(RichText::new(lbl).color(theme::ACCENT_EMERALD).size(12.5));
            });
        });
    });

    ui.add_space(16.0);

    ui.columns(2, |cols| {
        theme::card_frame().show(&mut cols[0], |ui| {
            theme::section_label(ui, "Screen Anchor");
            ui.add_space(8.0);

            let grid = [
                [
                    OverlayPosition::TopLeft,
                    OverlayPosition::TopCenter,
                    OverlayPosition::TopRight,
                ],
                [
                    OverlayPosition::MiddleLeft,
                    OverlayPosition::Center,
                    OverlayPosition::MiddleRight,
                ],
                [
                    OverlayPosition::BottomLeft,
                    OverlayPosition::BottomCenter,
                    OverlayPosition::BottomRight,
                ],
            ];
            for row in grid {
                ui.horizontal(|ui| {
                    for pos in row {
                        let active = state.overlay_draft.position == pos;
                        if theme::flat_button(ui, pos.label(), active).clicked() {
                            state.overlay_draft.position = pos;
                            changed = true;
                        }
                    }
                });
            }

            ui.add_space(14.0);
            theme::section_label(ui, "HUD Metrics");
            ui.add_space(6.0);

            let toggles: [(&str, &mut bool); 7] = [
                ("FPS Counter", &mut state.overlay_draft.show_fps),
                ("1% Low FPS", &mut state.overlay_draft.show_1pct_low),
                ("Frame Time Graph", &mut state.overlay_draft.show_frametime_graph),
                ("GPU Load (%)", &mut state.overlay_draft.show_gpu_load),
                ("Core Clock (MHz)", &mut state.overlay_draft.show_clock),
                ("Temperature (°C)", &mut state.overlay_draft.show_temp),
                ("Power Draw (W)", &mut state.overlay_draft.show_power),
            ];
            for (name, flag) in toggles {
                ui.horizontal(|ui| {
                    ui.label(RichText::new(name).color(theme::TEXT_PRIMARY).size(12.5));
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        if theme::flat_toggle(ui, flag).changed() {
                            changed = true;
                        }
                    });
                });
            }

            ui.add_space(14.0);
            theme::section_label(ui, "Layout & Opacity");
            ui.add_space(6.0);
            ui.horizontal(|ui| {
                for layout in [
                    OverlayLayout::CompactRow,
                    OverlayLayout::VerticalStack,
                    OverlayLayout::MinimalFps,
                ] {
                    let active = state.overlay_draft.layout == layout;
                    if theme::flat_button(ui, layout.label(), active).clicked() {
                        state.overlay_draft.layout = layout;
                        changed = true;
                    }
                }
            });

            ui.add_space(8.0);
            ui.label(
                RichText::new(format!("Background Opacity · {}%", state.overlay_draft.opacity_pct))
                    .color(theme::TEXT_SECONDARY)
                    .size(12.0),
            );
            if ui
                .add(
                    egui::Slider::new(&mut state.overlay_draft.opacity_pct, 0..=100)
                        .show_value(false),
                )
                .changed()
            {
                changed = true;
            }
        });

        theme::card_frame().show(&mut cols[1], |ui| {
            theme::section_label(ui, "Live HUD Preview (16:9 Viewport)");
            ui.add_space(10.0);

            let width = ui.available_width();
            let height = (width * 9.0 / 16.0).max(260.0);
            let (vp_rect, _) = ui.allocate_exact_size(Vec2::new(width, height), egui::Sense::hover());
            let painter = ui.painter();

            painter.rect_filled(vp_rect, Rounding::same(8.0), theme::BG_BASE);

            if state.overlay_draft.enabled {
                let mut parts: Vec<String> = Vec::new();
                if state.overlay_draft.show_fps {
                    parts.push("61 FPS".to_string());
                }
                if state.overlay_draft.show_1pct_low {
                    parts.push("1% 54".to_string());
                }
                if state.overlay_draft.show_gpu_load {
                    parts.push("GPU 68%".to_string());
                }
                if state.overlay_draft.show_clock {
                    parts.push("850 MHz".to_string());
                }
                if state.overlay_draft.show_temp {
                    parts.push("54°C".to_string());
                }
                if state.overlay_draft.show_power {
                    parts.push("3.4W".to_string());
                }
                let text = if parts.is_empty() {
                    "RMax".to_string()
                } else if state.overlay_draft.layout == OverlayLayout::VerticalStack {
                    parts.join("\n")
                } else {
                    parts.join("  ·  ")
                };

                let hud_size = match state.overlay_draft.layout {
                    OverlayLayout::VerticalStack => {
                        Vec2::new(124.0, (parts.len().max(1) as f32) * 19.0 + 16.0)
                    }
                    OverlayLayout::MinimalFps => Vec2::new(92.0, 32.0),
                    OverlayLayout::CompactRow => {
                        Vec2::new((text.len() as f32 * 6.8 + 24.0).min(vp_rect.width() - 24.0), 34.0)
                    }
                };

                let pad = 14.0;
                let x = match state.overlay_draft.position {
                    OverlayPosition::TopLeft | OverlayPosition::MiddleLeft | OverlayPosition::BottomLeft => {
                        vp_rect.left() + pad
                    }
                    OverlayPosition::TopCenter | OverlayPosition::Center | OverlayPosition::BottomCenter => {
                        vp_rect.center().x - hud_size.x * 0.5
                    }
                    OverlayPosition::TopRight | OverlayPosition::MiddleRight | OverlayPosition::BottomRight => {
                        vp_rect.right() - pad - hud_size.x
                    }
                };
                let y = match state.overlay_draft.position {
                    OverlayPosition::TopLeft | OverlayPosition::TopCenter | OverlayPosition::TopRight => {
                        vp_rect.top() + pad
                    }
                    OverlayPosition::MiddleLeft | OverlayPosition::Center | OverlayPosition::MiddleRight => {
                        vp_rect.center().y - hud_size.y * 0.5
                    }
                    OverlayPosition::BottomLeft | OverlayPosition::BottomCenter | OverlayPosition::BottomRight => {
                        vp_rect.bottom() - pad - hud_size.y
                    }
                };

                let hud_rect = Rect::from_min_size(Pos2::new(x, y), hud_size);
                let alpha = ((state.overlay_draft.opacity_pct as f32 / 100.0) * 235.0) as u8;
                painter.rect_filled(
                    hud_rect,
                    Rounding::same(6.0),
                    Color32::from_rgba_unmultiplied(16, 19, 25, alpha),
                );
                painter.text(
                    Pos2::new(hud_rect.left() + 12.0, hud_rect.center().y),
                    egui::Align2::LEFT_CENTER,
                    text,
                    egui::FontId::monospace(11.5),
                    theme::TEXT_PRIMARY,
                );
            }
        });
    });

    if changed {
        driver.set_overlay_config(state.overlay_draft.clone());
    }
}
