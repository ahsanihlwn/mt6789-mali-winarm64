use crate::driver::GpuDriver;
use crate::theme;
use eframe::egui::{self, RichText};

/// ABOUT: Clean typographic branding ("RMax · by rennsproject") without side accent bars.
pub fn show(ui: &mut egui::Ui, driver: &dyn GpuDriver) {
    let id = driver.identity();

    theme::card_frame().show(ui, |ui| {
        ui.vertical(|ui| {
            ui.label(
                RichText::new("RMax")
                    .color(theme::TEXT_PRIMARY)
                    .size(26.0),
            );
            ui.add_space(2.0);
            ui.label(
                RichText::new("by rennsproject  ·  v0.1.0")
                    .color(theme::TEXT_SECONDARY)
                    .size(13.0),
            );
        });
    });

    ui.add_space(16.0);

    theme::card_frame().show(ui, |ui| {
        theme::section_label(ui, "Driver & Runtime");
        ui.add_space(10.0);

        let rows = [
            ("Target GPU", id.model.as_str()),
            ("Architecture", id.architecture.as_str()),
            ("Kernel Interface", id.driver_interface.as_str()),
            ("Device Node", id.device_node.as_str()),
            (
                "Backend Mode",
                if id.is_dummy {
                    "Dummy Simulation"
                } else {
                    "Live Hardware"
                },
            ),
                    ];

        for (k, v) in rows {
            theme::tile_frame().show(ui, |ui| {
                ui.horizontal(|ui| {
                    ui.label(RichText::new(k).color(theme::TEXT_MUTED).size(12.5));
                    ui.with_layout(egui::Layout::right_to_left(egui::Align::Center), |ui| {
                        ui.label(RichText::new(v).color(theme::TEXT_PRIMARY).size(12.5));
                    });
                });
            });
            ui.add_space(8.0);
        }
    });
}
