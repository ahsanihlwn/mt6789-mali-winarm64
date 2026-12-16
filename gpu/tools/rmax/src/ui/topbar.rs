use crate::theme;
use crate::ui::{ActiveTab, UiState};
use eframe::egui::{self, RichText, Rounding, Stroke, Vec2};

/// Flush architectural topbar: "RMax" + sharp full-height tab segments.
pub fn show(ui: &mut egui::Ui, state: &mut UiState) {
    ui.horizontal(|ui| {
        ui.label(
            RichText::new("RMax")
                .color(theme::TEXT_PRIMARY)
                .size(16.0),
        );

        ui.add_space(28.0);

        ui.spacing_mut().item_spacing.x = 2.0;
        for tab in ActiveTab::ALL {
            let active = state.active_tab == tab;
            let fill = if active {
                theme::ACCENT_RED
            } else {
                theme::BG_NAV
            };
            let fg = if active {
                theme::TEXT_ON_ACCENT
            } else {
                theme::TEXT_MUTED
            };
            let btn = egui::Button::new(RichText::new(tab.label()).color(fg).size(11.5))
                .fill(fill)
                .stroke(Stroke::NONE)
                .rounding(Rounding::same(2.0))
                .min_size(Vec2::new(78.0, 28.0));
            if ui.add(btn).clicked() {
                state.active_tab = tab;
            }
        }
    });
}
