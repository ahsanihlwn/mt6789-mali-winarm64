use crate::driver::GpuDriver;
use crate::theme;
use crate::ui::{ActiveTab, UiState};
use eframe::egui::{self, Color32, Pos2, RichText, Rounding, Stroke, Vec2};

/// HOME: Hardware model + Live Telemetry + Telemetry Graph + Quick Profile Jump Strip.
/// Driver backend/kernel metadata lives exclusively in About (zero duplication).
pub fn show(ui: &mut egui::Ui, state: &mut UiState, driver: &dyn GpuDriver) {
    let id = driver.identity();
    let tel = driver.telemetry();

    // 1. Hardware Identity Banner
    theme::card_frame().show(ui, |ui| {
        theme::section_label(ui, "Active Graphics Processor");
        ui.add_space(4.0);
        ui.label(
            RichText::new(&id.model)
                .color(theme::TEXT_PRIMARY)
                .size(23.0)
                ,
        );
        ui.label(
            RichText::new(format!("{}  ·  {}", id.architecture, id.api_support))
                .color(theme::TEXT_SECONDARY)
                .size(12.5),
        );
    });

    ui.add_space(16.0);

    // 2. Live Telemetry Matrix (muted cohesive accents)
    theme::card_frame().show(ui, |ui| {
        theme::section_label(ui, "Live Telemetry");
        ui.add_space(10.0);

        let metrics = [
            (
                "GPU LOAD",
                format!("{:.0}%", tel.utilization_pct),
                theme::ACCENT_RED_SOFT,
                tel.utilization_pct / 100.0,
            ),
            (
                "CORE CLOCK",
                format!("{} MHz", tel.core_clock_mhz),
                theme::TEXT_PRIMARY,
                (tel.core_clock_mhz as f32 / 1050.0).clamp(0.0, 1.0),
            ),
            (
                "TEMPERATURE",
                format!("{:.1} °C", tel.temp_celsius),
                theme::ACCENT_AMBER,
                (tel.temp_celsius / 95.0).clamp(0.0, 1.0),
            ),
            (
                "POWER DRAW",
                format!("{:.1} W", tel.power_watts),
                theme::ACCENT_AMBER,
                (tel.power_watts / 6.0).clamp(0.0, 1.0),
            ),
            (
                "MEM BANDWIDTH",
                format!("{:.1} GB/s", tel.mem_bandwidth_gbs),
                theme::ACCENT_CYAN,
                (tel.mem_bandwidth_gbs / 24.0).clamp(0.0, 1.0),
            ),
            (
                "FRAME PACING",
                format!("{:.0} FPS · {:.1} ms", tel.fps, tel.frame_time_ms),
                theme::ACCENT_EMERALD,
                (tel.fps / 120.0).clamp(0.0, 1.0),
            ),
        ];

        ui.columns(3, |cols| {
            for (idx, (label, value, accent, ratio)) in metrics.iter().enumerate() {
                let col = &mut cols[idx % 3];
                theme::tile_frame().show(col, |ui| {
                    ui.label(
                        RichText::new(*label)
                            .color(theme::TEXT_MUTED)
                            .size(10.0)
                            ,
                    );
                    ui.add_space(4.0);
                    ui.label(RichText::new(value).color(*accent).size(20.0));
                    ui.add_space(8.0);
                    let (bar_rect, _) = ui.allocate_exact_size(
                        Vec2::new(ui.available_width(), 4.5),
                        egui::Sense::hover(),
                    );
                    ui.painter()
                        .rect_filled(bar_rect, Rounding::same(2.5), theme::SURFACE_3);
                    let mut fill_rect = bar_rect;
                    fill_rect.set_width(bar_rect.width() * ratio);
                    ui.painter()
                        .rect_filled(fill_rect, Rounding::same(2.5), *accent);
                });
                col.add_space(10.0);
            }
        });
    });

    ui.add_space(16.0);

    // 3. Live Utilization & Frame Time History Chart
    theme::card_frame().show(ui, |ui| {
        ui.horizontal(|ui| {
            theme::section_label(ui, "Utilization & Frame Time History");
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                ui.label(
                    RichText::new("■ Frame Time (ms)")
                        .color(theme::ACCENT_EMERALD)
                        .size(11.0),
                );
                ui.add_space(12.0);
                ui.label(
                    RichText::new("■ GPU Load (%)")
                        .color(theme::ACCENT_RED_SOFT)
                        .size(11.0),
                );
            });
        });
        ui.add_space(10.0);

        let chart_size = Vec2::new(ui.available_width(), 150.0);
        let (rect, _) = ui.allocate_exact_size(chart_size, egui::Sense::hover());
        let painter = ui.painter();
        painter.rect_filled(rect, Rounding::same(8.0), theme::SURFACE_2);

        draw_series(
            painter,
            rect.shrink(12.0),
            &tel.util_history,
            0.0,
            100.0,
            theme::ACCENT_RED_SOFT,
        );
        draw_series(
            painter,
            rect.shrink(12.0),
            &tel.frametime_history,
            0.0,
            33.0,
            theme::ACCENT_EMERALD,
        );
    });

    ui.add_space(16.0);

    // 4. Active Module Quick-Jump Strip
    let tuning = driver.get_tuning();
    let rec = driver.get_record_config();
    let ov = driver.get_overlay_config();

    ui.columns(3, |cols| {
        quick_jump_card(
            &mut cols[0],
            "TUNING PROFILE",
            tuning.preset.label(),
            "Open →",
            || state.active_tab = ActiveTab::Tuning,
        );
        quick_jump_card(
            &mut cols[1],
            "CAPTURE ENCODER",
            &format!(
                "{} {}p{}",
                rec.codec.label(),
                rec.resolution.trim_end_matches('p'),
                rec.fps
            ),
            "Open →",
            || state.active_tab = ActiveTab::Record,
        );
        let ov_summary = if ov.enabled {
            format!("Active · {}", ov.position.label())
        } else {
            "Disabled".to_string()
        };
        quick_jump_card(
            &mut cols[2],
            "FPS OVERLAY",
            &ov_summary,
            "Open →",
            || state.active_tab = ActiveTab::Overlay,
        );
    });
}

fn quick_jump_card(
    ui: &mut egui::Ui,
    title: &str,
    summary: &str,
    action: &str,
    mut on_click: impl FnMut(),
) {
    theme::card_frame().show(ui, |ui| {
        ui.horizontal(|ui| {
            ui.vertical(|ui| {
                ui.label(
                    RichText::new(title)
                        .color(theme::TEXT_MUTED)
                        .size(10.0)
                        ,
                );
                ui.add_space(3.0);
                ui.label(
                    RichText::new(summary)
                        .color(theme::TEXT_PRIMARY)
                        .size(14.5)
                        ,
                );
            });
            ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                if theme::flat_button(ui, action, false).clicked() {
                    on_click();
                }
            });
        });
    });
}

fn draw_series(
    painter: &egui::Painter,
    rect: egui::Rect,
    values: &[f32],
    min_v: f32,
    max_v: f32,
    color: Color32,
) {
    if values.len() < 2 {
        return;
    }
    let step_x = rect.width() / (values.len() - 1) as f32;
    let pts: Vec<Pos2> = values
        .iter()
        .enumerate()
        .map(|(i, &v)| {
            let norm = ((v - min_v) / (max_v - min_v)).clamp(0.0, 1.0);
            Pos2::new(
                rect.left() + i as f32 * step_x,
                rect.bottom() - norm * rect.height(),
            )
        })
        .collect();
    painter.add(egui::Shape::line(pts, Stroke::new(2.0, color)));
}
