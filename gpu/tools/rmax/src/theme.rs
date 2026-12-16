use windows_reactor::{Color, CornerRadius, Thickness};

pub const BG_BASE: Color = Color::rgb(8, 9, 12);
pub const BG_NAV: Color = Color::rgb(13, 15, 20);
pub const SURFACE_1: Color = Color::rgb(17, 20, 27);
pub const SURFACE_2: Color = Color::rgb(23, 27, 36);
pub const SURFACE_3: Color = Color::rgb(31, 36, 48);

pub const ACCENT_RED: Color = Color::rgb(158, 42, 51);
pub const ACCENT_RED_SOFT: Color = Color::rgb(196, 69, 79);
pub const ACCENT_EMERALD: Color = Color::rgb(82, 148, 122);
pub const ACCENT_AMBER: Color = Color::rgb(184, 138, 72);
pub const ACCENT_CYAN: Color = Color::rgb(90, 134, 166);

pub const TEXT_PRIMARY: Color = Color::rgb(218, 224, 232);
pub const TEXT_ON_ACCENT: Color = Color::rgb(242, 235, 236);
pub const TEXT_SECONDARY: Color = Color::rgb(134, 144, 162);
pub const TEXT_MUTED: Color = Color::rgb(86, 95, 112);

pub fn card_radius() -> CornerRadius {
    CornerRadius::uniform(4.0)
}

pub fn card_padding() -> Thickness {
    Thickness::uniform(14.0)
}

pub fn tile_padding() -> Thickness {
    Thickness::xy(12.0, 9.0)
}
