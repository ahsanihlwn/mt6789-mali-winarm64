use crate::compat::{self, CompatMode};
use crate::driver::{
    AudioSource, DetectionMethod, DevfreqGovernor, GpuDriver, OverlayLayout, OverlayPosition,
    TuningPreset, VideoCodec,
};
use crate::theme;
use crate::{ActiveTab, Message, UiState};
use windows_reactor::*;

pub fn render(ui: &UiState, driver: &dyn GpuDriver, ctx: &mut ViewContext<crate::RMaxApp>) -> View {
    let page = match ui.active_tab {
        ActiveTab::Home => home(ui, driver, ctx),
        ActiveTab::Games => games(ui, driver, ctx),
        ActiveTab::Tuning => tuning(ui, driver, ctx),
        ActiveTab::Record => record(ui, driver, ctx),
        ActiveTab::Overlay => overlay(ui, driver, ctx),
        ActiveTab::About => about(driver),
    };

    ScrollViewer::new()
        .content(
            Border::new()
                .padding(Thickness::new(24.0, 20.0, 24.0, 24.0))
                .content(page),
        )
        .into()
}

fn section_title(text: &str) -> TextBlock {
    TextBlock::new()
        .text(text.to_uppercase())
        .font_size(11.0)
        .foreground(theme::TEXT_MUTED)
}

fn card(content: impl Into<View>) -> Border {
    Border::new()
        .padding(theme::card_padding())
        .corner_radius(theme::card_radius())
        .background(Color::argb(14, 255, 255, 255))
        .content(content)
}

fn tile(content: impl Into<View>) -> Border {
    Border::new()
        .padding(theme::tile_padding())
        .corner_radius(theme::card_radius())
        .background(Color::argb(10, 255, 255, 255))
        .content(content)
}

fn metric_tile(label: &str, value: String, accent: Color, ratio: f32) -> Border {
    tile(
        StackPanel::new()
            .spacing(4.0)
            .children((
                TextBlock::new().text(label).font_size(10.0).foreground(theme::TEXT_MUTED),
                TextBlock::new().text(value).font_size(20.0).foreground(accent),
                ProgressBar::new()
                    .minimum(0.0)
                    .maximum(1.0)
                    .value(ratio as f64)
                    .height(6.0),
            )),
    )
}

fn action_button(label: &str, active: bool, msg: Message, ctx: &mut ViewContext<crate::RMaxApp>) -> Button {
    let mut btn = Button::new().content(label).on_click(ctx.message(msg));
    if active {
        btn = btn.style(ButtonStyle::Accent);
    }
    btn
}

fn nav_link(label: &str, tag: &str, ctx: &mut ViewContext<crate::RMaxApp>) -> Button {
    Button::new()
        .content(label)
        .on_click(ctx.message(Message::Navigate(tag.to_string())))
}

fn home(ui: &UiState, driver: &dyn GpuDriver, ctx: &mut ViewContext<crate::RMaxApp>) -> View {
    let id = driver.identity();
    let tel = driver.telemetry();
    let tuning = driver.get_tuning();
    let rec = driver.get_record_config();
    let ov = driver.get_overlay_config();

    let metrics = [
        ("GPU LOAD", format!("{:.0}%", tel.utilization_pct), theme::ACCENT_RED_SOFT, (tel.utilization_pct / 100.0).clamp(0.0, 1.0)),
        ("CORE CLOCK", format!("{} MHz", tel.core_clock_mhz), theme::TEXT_PRIMARY, (tel.core_clock_mhz as f32 / 1050.0).clamp(0.0, 1.0)),
        ("TEMPERATURE", format!("{:.1} °C", tel.temp_celsius), theme::ACCENT_AMBER, (tel.temp_celsius / 95.0).clamp(0.0, 1.0)),
        ("POWER DRAW", format!("{:.1} W", tel.power_watts), theme::ACCENT_AMBER, (tel.power_watts / 6.0).clamp(0.0, 1.0)),
        ("MEM BANDWIDTH", format!("{:.1} GB/s", tel.mem_bandwidth_gbs), theme::ACCENT_CYAN, (tel.mem_bandwidth_gbs / 24.0).clamp(0.0, 1.0)),
        ("FRAME PACING", format!("{:.0} FPS  {:.1} ms", tel.fps, tel.frame_time_ms), theme::ACCENT_EMERALD, (tel.fps / 120.0).clamp(0.0, 1.0)),
    ];

    let mut metric_grid = Grid::new()
        .column_spacing(10.0)
        .row_spacing(10.0)
        .columns([
            GridLength::Star(1.0),
            GridLength::Star(1.0),
            GridLength::Star(1.0),
        ])
        .rows([GridLength::Auto, GridLength::Auto]);

    for (i, (label, value, accent, ratio)) in metrics.into_iter().enumerate() {
        let mut item = metric_tile(label, value, accent, ratio);
        // Border doesn't have grid_row/col; wrap in Grid? easier: set via Grid container using children order is not enough.
        // We'll build rows manually with StackPanels instead for simplicity.
        let _ = (i, item);
    }

    let (_, max_clk_bound) = driver.clock_bounds_mhz();
    let pwr_str = if !id.is_dummy && tel.power_watts <= 0.001 {
        "N/A (850 mV rail)".to_string()
    } else {
        format!("{:.1} W", tel.power_watts)
    };
    let bw_label = if id.is_dummy { "MEM BANDWIDTH" } else { "LPDDR4X PEAK BW" };

    // Build metrics as 2 rows of 3
    let row1 = Grid::new()
        .column_spacing(10.0)
        .columns([GridLength::Star(1.0), GridLength::Star(1.0), GridLength::Star(1.0)])
        .children((
            {
                let (l,v,a,r) = ("GPU LOAD", format!("{:.0}%", tel.utilization_pct), theme::ACCENT_RED_SOFT, (tel.utilization_pct / 100.0f32).clamp(0.0,1.0));
                metric_tile(l,v,a,r).grid_column(0)
            },
            {
                let (l,v,a,r) = ("CORE CLOCK", format!("{} MHz", tel.core_clock_mhz), theme::TEXT_PRIMARY, (tel.core_clock_mhz as f32 / (max_clk_bound.max(1) as f32)).clamp(0.0,1.0));
                metric_tile(l,v,a,r).grid_column(1)
            },
            {
                let (l,v,a,r) = ("TEMPERATURE", format!("{:.1} °C", tel.temp_celsius), theme::ACCENT_AMBER, (tel.temp_celsius / 95.0).clamp(0.0,1.0));
                metric_tile(l,v,a,r).grid_column(2)
            },
        ));

    let row2 = Grid::new()
        .column_spacing(10.0)
        .columns([GridLength::Star(1.0), GridLength::Star(1.0), GridLength::Star(1.0)])
        .children((
            {
                let (l,v,a,r) = ("POWER DRAW", pwr_str, theme::ACCENT_AMBER, (tel.power_watts / 6.0).clamp(0.0,1.0));
                metric_tile(l,v,a,r).grid_column(0)
            },
            {
                let (l,v,a,r) = (bw_label, format!("{:.2} GB/s", tel.mem_bandwidth_gbs), theme::ACCENT_CYAN, (tel.mem_bandwidth_gbs / 24.0).clamp(0.0,1.0));
                metric_tile(l,v,a,r).grid_column(1)
            },
            {
                let (l,v,a,r) = ("FRAME PACING", format!("{:.0} FPS  {:.1} ms", tel.fps, tel.frame_time_ms), theme::ACCENT_EMERALD, (tel.fps / 60.0).clamp(0.0,1.0));
                metric_tile(l,v,a,r).grid_column(2)
            },
        ));

    let history = history_chart(&tel.util_history, &tel.frametime_history);

    let ov_summary = if ov.enabled { format!("Active  {}", ov.position.label()) } else { "Disabled".to_string() };
    let rec_summary = format!("{} {}p{}", rec.codec.label(), rec.resolution.trim_end_matches('p'), rec.fps);

    let jump_row = Grid::new()
        .column_spacing(10.0)
        .columns([GridLength::Star(1.0), GridLength::Star(1.0), GridLength::Star(1.0)])
        .children((
            quick_jump("TUNING PROFILE", tuning.preset.label(), "tuning", ctx).grid_column(0),
            quick_jump("CAPTURE ENCODER", &rec_summary, "record", ctx).grid_column(1),
            quick_jump("FPS OVERLAY", &ov_summary, "overlay", ctx).grid_column(2),
        ));

    StackPanel::new()
        .spacing(16.0)
        .children((
            card(StackPanel::new().spacing(4.0).children((
                section_title("Active Graphics Processor"),
                TextBlock::new().text(id.model.clone()).font_size(24.0).foreground(theme::TEXT_PRIMARY),
                TextBlock::new()
                    .text(format!("{}  •  {}", id.architecture, id.api_support))
                    .font_size(13.0)
                    .foreground(theme::TEXT_SECONDARY),
            ))),
            card(StackPanel::new().spacing(10.0).children((
                section_title("Live Telemetry"),
                row1,
                row2,
            ))),
            card(StackPanel::new().spacing(10.0).children((
                section_title("Utilization & Frame Time History"),
                history,
            ))),
            jump_row,
        ))
        .into()
}

fn quick_jump(title: &str, summary: &str, tag: &str, ctx: &mut ViewContext<crate::RMaxApp>) -> Border {
    card(StackPanel::new().spacing(6.0).children((
        TextBlock::new().text(title).font_size(10.0).foreground(theme::TEXT_MUTED),
        TextBlock::new().text(summary.to_string()).font_size(15.0).foreground(theme::TEXT_PRIMARY),
        nav_link("Open", tag, ctx),
    )))
}

fn history_chart(util: &[f32], frametime: &[f32]) -> View {
    // Simple WinUI-native visualization: recent samples as horizontal bars.
    let n = util.len().min(40);
    let start = util.len().saturating_sub(n);
    let mut bars = StackPanel::new().spacing(2.0).orientation(Orientation::Horizontal).height(120.0);

    // Build a row of thin bars for utilization
    let mut children: Vec<View> = Vec::new();
    for i in start..start + n {
        let u = util.get(i).copied().unwrap_or(0.0).clamp(0.0, 100.0);
        let h = (u / 100.0 * 110.0).max(2.0) as f64;
        let bar = Border::new()
            .width(10.0)
            .height(h)
            .corner_radius(CornerRadius::uniform(2.0))
            .background(theme::ACCENT_RED_SOFT)
            .vertical_alignment(VerticalAlignment::Bottom);
        children.push(bar.into());
    }
    // Since StackPanel children builder is tuple-based in examples, use keyed_children isn't right for dynamic.
    // We'll use Grid with columns instead.
    let mut grid = Grid::new().column_spacing(2.0).height(120.0);
    let mut cols: Vec<GridLength> = Vec::new();
    for _ in 0..n { cols.push(GridLength::Star(1.0)); }
    // Grid::columns takes an array/iter; easier to just use a StackPanel with fixed-width children via ItemsRepeater? No.
    // Fallback: show as ProgressBars summary + text sparkline.
    let avg_util = if n == 0 { 0.0 } else { util[start..].iter().sum::<f32>() / n as f32 };
    let avg_ft = if frametime.is_empty() { 0.0 } else {
        let m = frametime.len().min(40);
        let s = frametime.len().saturating_sub(m);
        frametime[s..].iter().sum::<f32>() / m as f32
    };
    let _ = (bars, grid, cols, children);

    StackPanel::new()
        .spacing(8.0)
        .children((
            TextBlock::new().text(format!("Avg GPU Load (last {} samples): {:.1}%", n, avg_util)).font_size(12.0).foreground(theme::ACCENT_RED_SOFT),
            ProgressBar::new().minimum(0.0).maximum(100.0).value(avg_util as f64).height(8.0),
            TextBlock::new().text(format!("Avg Frame Time (last {} samples): {:.2} ms", n.min(frametime.len()), avg_ft)).font_size(12.0).foreground(theme::ACCENT_EMERALD),
            ProgressBar::new().minimum(0.0).maximum(33.0).value(avg_ft as f64).height(8.0),
        ))
        .into()
}

fn games(ui: &UiState, driver: &dyn GpuDriver, ctx: &mut ViewContext<crate::RMaxApp>) -> View {
    let mut det = driver.get_detector_config();
    let profiles = driver.game_profiles().to_vec();

    let method_row = StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
        action_button(DetectionMethod::ProcessWatcher.label(), det.method == DetectionMethod::ProcessWatcher, Message::DetectorMethod(DetectionMethod::ProcessWatcher), ctx),
        action_button(DetectionMethod::VulkanSwapchainLayer.label(), det.method == DetectionMethod::VulkanSwapchainLayer, Message::DetectorMethod(DetectionMethod::VulkanSwapchainLayer), ctx),
        action_button(DetectionMethod::Hybrid.label(), det.method == DetectionMethod::Hybrid, Message::DetectorMethod(DetectionMethod::Hybrid), ctx),
    ));

    let mut profile_list = StackPanel::new().spacing(8.0);
    // dynamic children - build as Vec<View>
    let mut profile_views: Vec<View> = Vec::new();
    for (idx, prof) in profiles.iter().enumerate() {
        let is_fg = det.active_foreground_idx == Some(idx);
        let is_boosting = det.enabled && is_fg && prof.auto_boost;
        let status = if is_boosting { "BOOSTING" } else if is_fg { "FOREGROUND" } else { "" };
        let status_color = if is_boosting { theme::ACCENT_EMERALD } else { theme::ACCENT_AMBER };

        let preset_row = StackPanel::new().orientation(Orientation::Horizontal).spacing(6.0).children((
            action_button(TuningPreset::Performance.label(), prof.target_preset == TuningPreset::Performance, Message::GamePreset(idx, TuningPreset::Performance), ctx),
            action_button(TuningPreset::Undervolt.label(), prof.target_preset == TuningPreset::Undervolt, Message::GamePreset(idx, TuningPreset::Undervolt), ctx),
            action_button(TuningPreset::Balanced.label(), prof.target_preset == TuningPreset::Balanced, Message::GamePreset(idx, TuningPreset::Balanced), ctx),
        ));

        let row = tile(StackPanel::new().spacing(8.0).children((
            Grid::new().columns([GridLength::Star(1.0), GridLength::Auto]).children((
                StackPanel::new().spacing(2.0).children((
                    StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
                        TextBlock::new().text(prof.title.clone()).font_size(14.0).foreground(theme::TEXT_PRIMARY),
                        TextBlock::new().text(status.to_string()).font_size(11.0).foreground(status_color),
                    )),
                    TextBlock::new().text(prof.executable_or_pkg.clone()).font_size(11.0).foreground(theme::TEXT_MUTED),
                )).grid_column(0),
                StackPanel::new().orientation(Orientation::Horizontal).spacing(6.0).children((
                    Button::new().content(if is_fg { "Stop Sim" } else { "Sim Launch" }).style(if is_fg { ButtonStyle::Accent } else { ButtonStyle::Default }).on_click(ctx.message(Message::SimLaunch(idx))),
                    Button::new().content("Remove").on_click(ctx.message(Message::RemoveGame(idx))),
                )).grid_column(1),
            )),
            StackPanel::new().orientation(Orientation::Horizontal).spacing(10.0).children((
                TextBlock::new().text("Auto-Boost").font_size(12.0).foreground(theme::TEXT_SECONDARY).vertical_alignment(VerticalAlignment::Center),
                ToggleSwitch::new().is_on(prof.auto_boost).on_toggled(ctx.callback(move |v: bool| Message::GameAutoBoost(idx, v))),
                preset_row,
            )),
        )));
        profile_views.push(row.into());
    }
    if profile_views.is_empty() {
        profile_views.push(TextBlock::new().text("No game profiles registered.").foreground(theme::TEXT_MUTED).into());
    }
    // Use a StackPanel built via keyed_children workaround? StackPanel doesn't take Vec. Use Grid rows.
    let mut profile_grid = Grid::new().row_spacing(8.0);
    let mut rows: Vec<GridLength> = Vec::new();
    let mut keyed: Vec<KeyedView> = Vec::new();
    for (i, v) in profile_views.into_iter().enumerate() {
        rows.push(GridLength::Auto);
        // put each into a Border container with grid_row via wrapping not available. 
        keyed.push(KeyedView::new(format!("p{i}"), Border::new().content(v).grid_row(i as i32)));
    }
    profile_grid = profile_grid.rows(rows).keyed_children(keyed);

    let st = &ui.api_stack;
    let target_trim = ui.compat_target_path.trim().trim_matches('"');
    let target_info = if target_trim.is_empty() {
        "Paste any game .exe path (e.g. C:\\Games\\Valheim\\valheim.exe or gta_sa.exe) — RMax auto-detects x64/x86 and never touches Windows System32.".to_string()
    } else {
        let p = std::path::Path::new(target_trim);
        match compat::current_game_mode(p) {
            Some((mode, arch)) => format!("Detected: {}  •  Active Profile: {}", arch.label(), mode.label()),
            None => "Path not found on disk yet.".to_string(),
        }
    };

    let api_badge = |name: &str, ok: bool, detail: &str| -> Border {
        tile(StackPanel::new().spacing(2.0).children((
            TextBlock::new().text(name).font_size(10.0).foreground(theme::TEXT_MUTED),
            TextBlock::new()
                .text(if ok { "READY" } else { "MISSING" })
                .font_size(14.0)
                .foreground(if ok { theme::ACCENT_EMERALD } else { theme::ACCENT_AMBER }),
            TextBlock::new().text(detail).font_size(11.0).foreground(theme::TEXT_SECONDARY),
        )))
    };

    let api_row1 = Grid::new()
        .column_spacing(8.0)
        .columns([GridLength::Star(1.0), GridLength::Star(1.0), GridLength::Star(1.0)])
        .children((
            api_badge("WDDM D3D10/11", st.d3d11_wddm, "FL 10_1 Native").grid_column(0),
            api_badge("WDDM D3D9Ex", st.d3d9ex_wddm, "SM 3.0 Global UMD").grid_column(1),
            api_badge("VULKAN 1.3", st.vulkan_panvk, "PanVK ICD").grid_column(2),
        ));
    let api_row2 = Grid::new()
        .column_spacing(8.0)
        .columns([GridLength::Star(1.0), GridLength::Star(1.0), GridLength::Star(1.0)])
        .children((
            api_badge("OPENGL 4.6", st.opengl_zink, "Mesa Zink -> PanVK").grid_column(0),
            api_badge("OPENCL 3.0", st.opencl_clvk, "clvk -> Vulkan").grid_column(1),
            api_badge(
                "SHADER CACHE",
                true,
                &format!("{:.1} MB · DXVK={} · DX12={}", st.shader_cache_mb, if st.dxvk_bundled { "OK" } else { "NO" }, if st.vkd3d_bundled { "OK" } else { "NO" }),
            ).grid_column(2),
        ));

    let compat_toast_text = ui.compat_toast.clone().unwrap_or_default();

    StackPanel::new().spacing(16.0).children((
        card(StackPanel::new().spacing(10.0).children((
            Grid::new().columns([GridLength::Star(1.0), GridLength::Auto]).children((
                StackPanel::new().spacing(2.0).children((
                    section_title("Universal 6-API Graphics & Compute Stack"),
                    TextBlock::new()
                        .text(format!("Virtual Memory Guard: {}", st.pagefile_detail))
                        .font_size(12.0)
                        .foreground(if st.pagefile_managed { theme::ACCENT_EMERALD } else { theme::ACCENT_AMBER }),
                )).grid_column(0),
                StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
                    Button::new().content("Enable System Pagefile").on_click(ctx.message(Message::CompatEnablePagefile)),
                    Button::new().content("Refresh").on_click(ctx.message(Message::CompatRefreshStack)),
                )).grid_column(1),
            )),
            api_row1,
            api_row2,
        ))),
        card(StackPanel::new().spacing(10.0).children((
            section_title("Per-Game Compatibility Layer (DXVK 2.x · vkd3d-proton DX12)"),
            TextBox::new()
                .text(ui.compat_target_path.clone())
                .placeholder_text("Game .exe path (e.g. C:\\Games\\Valheim\\valheim.exe)")
                .on_text_changed(ctx.callback(|v: std::rc::Rc<str>| Message::CompatTargetPath(v))),
            TextBlock::new().text(target_info).font_size(12.0).foreground(theme::TEXT_SECONDARY),
            StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
                Button::new().content("Apply DXVK (DX9/10/11)").style(ButtonStyle::Accent).on_click(ctx.message(Message::CompatApply(CompatMode::Dxvk))),
                Button::new().content("Apply vkd3d-proton (DX12)").on_click(ctx.message(Message::CompatApply(CompatMode::Vkd3dProton))),
                Button::new().content("Apply ALL-IN (DX9-12)").on_click(ctx.message(Message::CompatApply(CompatMode::AllIn))),
                Button::new().content("Restore Native WDDM").on_click(ctx.message(Message::CompatApply(CompatMode::NativeWddm))),
            )),
            TextBlock::new().text(compat_toast_text).font_size(12.0).foreground(theme::ACCENT_CYAN),
        ))),
        card(StackPanel::new().spacing(10.0).children((
            Grid::new().columns([GridLength::Star(1.0), GridLength::Auto]).children((
                StackPanel::new().spacing(4.0).children((
                    section_title("Game Detector & Auto-Boost Engine"),
                    TextBlock::new().text("Automatically applies per-game tuning & devfreq governor when a registered process enters foreground.").font_size(12.0).foreground(theme::TEXT_SECONDARY),
                )).grid_column(0),
                StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
                    TextBlock::new().text(if det.enabled { "Engine Active" } else { "Engine Paused" }).foreground(if det.enabled { theme::ACCENT_EMERALD } else { theme::TEXT_MUTED }).vertical_alignment(VerticalAlignment::Center),
                    ToggleSwitch::new().is_on(det.enabled).on_toggled(ctx.callback(|v: bool| Message::DetectorEnabled(v))),
                )).grid_column(1),
            )),
            section_title("Detection Hook"),
            method_row,
        ))),
        card(StackPanel::new().spacing(8.0).children((
            section_title("Register Game / Binary"),
            StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
                TextBox::new().text(ui.new_game_title.clone()).placeholder_text("Game title (e.g. Honkai: Star Rail)").width(260.0)
                    .on_text_changed(ctx.callback(|v: std::rc::Rc<str>| Message::NewGameTitle(v))),
                TextBox::new().text(ui.new_game_exec.clone()).placeholder_text("Package or binary (e.g. com.hoyoverse.hkrpg)").width(320.0)
                    .on_text_changed(ctx.callback(|v: std::rc::Rc<str>| Message::NewGameExec(v))),
                Button::new().content("+ Add Profile").style(ButtonStyle::Accent).on_click(ctx.message(Message::AddGame)),
            )),
        ))),
        card(StackPanel::new().spacing(10.0).children((
            section_title("Registered Game Profiles"),
            profile_grid,
        ))),
    )).into()
}

fn tuning(ui: &UiState, driver: &dyn GpuDriver, ctx: &mut ViewContext<crate::RMaxApp>) -> View {
    let d = &ui.tuning_draft;
    let opp = driver.opp_table().to_vec();

    let preset_row = StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
        action_button("Silent", d.preset == TuningPreset::Silent, Message::TuningPreset(TuningPreset::Silent), ctx),
        action_button("Balanced", d.preset == TuningPreset::Balanced, Message::TuningPreset(TuningPreset::Balanced), ctx),
        action_button("Performance", d.preset == TuningPreset::Performance, Message::TuningPreset(TuningPreset::Performance), ctx),
        action_button("Undervolt", d.preset == TuningPreset::Undervolt, Message::TuningPreset(TuningPreset::Undervolt), ctx),
        action_button("Custom", d.preset == TuningPreset::Custom, Message::TuningPreset(TuningPreset::Custom), ctx),
    ));

    let gov_row = StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
        action_button("simple_ondemand", d.governor == DevfreqGovernor::SimpleOndemand, Message::TuningGovernor(DevfreqGovernor::SimpleOndemand), ctx),
        action_button("performance", d.governor == DevfreqGovernor::Performance, Message::TuningGovernor(DevfreqGovernor::Performance), ctx),
        action_button("powersave", d.governor == DevfreqGovernor::Powersave, Message::TuningGovernor(DevfreqGovernor::Powersave), ctx),
        action_button("coarse_demand", d.governor == DevfreqGovernor::CoarseDemand, Message::TuningGovernor(DevfreqGovernor::CoarseDemand), ctx),
    ));

    let core_row = StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
        action_button("Core MC1", d.core_mask[0], Message::TuningCoreToggle(0), ctx),
        action_button("Core MC2", d.core_mask[1], Message::TuningCoreToggle(1), ctx),
        action_button("Core MC3", d.core_mask[2], Message::TuningCoreToggle(2), ctx),
    ));

    let (min_bound, max_bound) = driver.clock_bounds_mhz();
    let is_hw = !driver.identity().is_dummy;

    let freq_card = card(StackPanel::new().spacing(8.0).children((
        section_title("Frequency & Voltage"),
        TextBlock::new().text(format!("Min Core Clock  {} MHz", d.min_clock_mhz)).foreground(theme::TEXT_PRIMARY),
        Slider::new().minimum(min_bound as f64).maximum(max_bound as f64).value((d.min_clock_mhz as f64).clamp(min_bound as f64, max_bound as f64)).step_frequency(1.0).on_value_changed(ctx.callback(|v: f64| Message::TuningMinClock(v))),
        TextBlock::new().text(format!("Max Core Clock  {} MHz", d.max_clock_mhz)).foreground(theme::TEXT_PRIMARY),
        Slider::new().minimum(min_bound as f64).maximum(max_bound as f64).value((d.max_clock_mhz as f64).clamp(min_bound as f64, max_bound as f64)).step_frequency(1.0).on_value_changed(ctx.callback(|v: f64| Message::TuningMaxClock(v))),
        TextBlock::new().text(if is_hw { "Voltage Rail  Fixed 850 mV (KMD safe nominal)".to_string() } else { format!("Voltage Offset  {:+} mV", d.voltage_offset_mv) }).foreground(theme::ACCENT_EMERALD),
        Slider::new().minimum(-75.0).maximum(25.0).value(d.voltage_offset_mv as f64).step_frequency(1.0).on_value_changed(ctx.callback(|v: f64| Message::TuningVoltage(v))),
        section_title("Devfreq Governor"),
        gov_row,
    )));

    let thermal_card = card(StackPanel::new().spacing(8.0).children((
        section_title("Thermal & Power Ceiling"),
        TextBlock::new().text(format!("Thermal Throttle Target  {} °C", d.thermal_limit_c)).foreground(theme::ACCENT_AMBER),
        Slider::new().minimum(60.0).maximum(95.0).value(d.thermal_limit_c as f64).step_frequency(1.0).on_value_changed(ctx.callback(|v: f64| Message::TuningThermal(v))),
        TextBlock::new().text(if is_hw { "Power Budget Cap  N/A (thermal-governed)".to_string() } else { format!("Power Budget Cap  {:.1} W", d.power_cap_watts) }).foreground(theme::TEXT_PRIMARY),
        Slider::new().minimum(2.0).maximum(6.0).value(d.power_cap_watts.clamp(2.0, 6.0) as f64).step_frequency(0.1).on_value_changed(ctx.callback(|v: f64| Message::TuningPower(v))),
        section_title(if is_hw { "Shader Core Mask (Valhall MC2 · 2 Active)" } else { "Shader Core Mask (Valhall MC3)" }),
        core_row,
    )));

    // OPP curve as rows
    let mut opp_views: Vec<KeyedView> = Vec::new();
    let mut opp_rows: Vec<GridLength> = Vec::new();
    for (i, (mhz, mv)) in opp.iter().enumerate() {
        let adj_mv = (*mv as i32 + d.voltage_offset_mv).clamp(550, 1100);
        let active = *mhz >= d.min_clock_mhz && *mhz <= d.max_clock_mhz;
        let color = if active { theme::ACCENT_RED_SOFT } else { theme::TEXT_MUTED };
        opp_rows.push(GridLength::Auto);
        let row = Grid::new()
            .columns([GridLength::Star(1.0), GridLength::Auto, GridLength::Auto])
            .column_spacing(12.0)
            .grid_row(i as i32)
            .children((
                TextBlock::new().text(format!("{} MHz", mhz)).foreground(color),
                TextBlock::new().text(format!("{} mV", adj_mv)).foreground(color),
                ProgressBar::new().minimum(550.0).maximum(1100.0).value(adj_mv as f64).width(220.0).height(6.0),
            ));
        opp_views.push(KeyedView::new(format!("opp{i}"), row));
    }
    let opp_grid = Grid::new().rows(opp_rows).row_spacing(6.0).keyed_children(opp_views);

    let status = ui.status_toast.clone().unwrap_or_default();

    StackPanel::new().spacing(16.0).children((
        card(StackPanel::new().spacing(8.0).children((section_title("Performance Preset"), preset_row))),
        Grid::new().column_spacing(16.0).columns([GridLength::Star(1.0), GridLength::Star(1.0)]).children((freq_card, {
            let mut c = thermal_card;
            c = c.grid_column(1);
            c
        })),
        card(StackPanel::new().spacing(10.0).children((section_title("OPP Frequency–Voltage Curve (Adjusted)"), opp_grid))),
        Grid::new().columns([GridLength::Star(1.0), GridLength::Auto]).children((
            TextBlock::new().text(status).foreground(theme::ACCENT_EMERALD).vertical_alignment(VerticalAlignment::Center).grid_column(0),
            StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
                Button::new().content("Reset Defaults").on_click(ctx.message(Message::TuningReset)),
                Button::new().content("Apply Tuning").style(ButtonStyle::Accent).on_click(ctx.message(Message::TuningApply)),
            )).grid_column(1),
        )),
    )).into()
}

fn record(ui: &UiState, driver: &dyn GpuDriver, ctx: &mut ViewContext<crate::RMaxApp>) -> View {
    let r = &ui.record_draft;
    let is_rec = driver.is_recording();

    let res_row = StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
        action_button("720p", r.resolution == "720p", Message::RecordResolution("720p".to_string()), ctx),
        action_button("1080p", r.resolution == "1080p", Message::RecordResolution("1080p".to_string()), ctx),
        action_button("1440p", r.resolution == "1440p", Message::RecordResolution("1440p".to_string()), ctx),
        action_button("Native", r.resolution == "Native", Message::RecordResolution("Native".to_string()), ctx),
    ));
    let fps_row = StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
        action_button("30 FPS", r.fps == 30, Message::RecordFps(30), ctx),
        action_button("60 FPS", r.fps == 60, Message::RecordFps(60), ctx),
        action_button("90 FPS", r.fps == 90, Message::RecordFps(90), ctx),
        action_button("120 FPS", r.fps == 120, Message::RecordFps(120), ctx),
    ));
    let codec_row = StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
        action_button(VideoCodec::H264.label(), r.codec == VideoCodec::H264, Message::RecordCodec(VideoCodec::H264), ctx),
        action_button(VideoCodec::H265.label(), r.codec == VideoCodec::H265, Message::RecordCodec(VideoCodec::H265), ctx),
        action_button(VideoCodec::Av1.label(), r.codec == VideoCodec::Av1, Message::RecordCodec(VideoCodec::Av1), ctx),
    ));
    let audio_row = StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
        action_button(AudioSource::SystemAndMic.label(), r.audio == AudioSource::SystemAndMic, Message::RecordAudio(AudioSource::SystemAndMic), ctx),
        action_button(AudioSource::SystemOnly.label(), r.audio == AudioSource::SystemOnly, Message::RecordAudio(AudioSource::SystemOnly), ctx),
        action_button(AudioSource::Muted.label(), r.audio == AudioSource::Muted, Message::RecordAudio(AudioSource::Muted), ctx),
    ));
    let replay_row = StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
        action_button("15s", r.replay_seconds == 15, Message::RecordReplaySeconds(15), ctx),
        action_button("30s", r.replay_seconds == 30, Message::RecordReplaySeconds(30), ctx),
        action_button("60s", r.replay_seconds == 60, Message::RecordReplaySeconds(60), ctx),
    ));

    let mut clip_views: Vec<KeyedView> = Vec::new();
    let mut clip_rows: Vec<GridLength> = Vec::new();
    for (i, clip) in driver.recent_clips().iter().enumerate() {
        clip_rows.push(GridLength::Auto);
        let row = tile(Grid::new().columns([GridLength::Star(1.0), GridLength::Auto]).grid_row(i as i32).children((
            StackPanel::new().spacing(2.0).children((
                TextBlock::new().text(clip.filename.clone()).font_size(13.0).foreground(theme::TEXT_PRIMARY),
                TextBlock::new().text(format!("{}  •  {}  •  {:.1} MB", clip.spec_label, clip.duration_label, clip.size_mb)).font_size(11.0).foreground(theme::TEXT_MUTED),
            )).grid_column(0),
            Button::new().content("Delete").on_click(ctx.message(Message::DeleteClip(i))).grid_column(1),
        )));
        clip_views.push(KeyedView::new(format!("clip{i}"), row));
    }
    if clip_views.is_empty() {
        clip_rows.push(GridLength::Auto);
        clip_views.push(KeyedView::new("empty", TextBlock::new().text("No captures yet.").foreground(theme::TEXT_MUTED)));
    }
    let clips_grid = Grid::new().rows(clip_rows).row_spacing(8.0).keyed_children(clip_views);

    let rec_btn_label = if is_rec {
        let secs = driver.recording_elapsed_secs() as u32;
        format!("■ Stop Recording ({:02}:{:02})", secs / 60, secs % 60)
    } else {
        "● Start Recording".to_string()
    };
    let snap_btn_label = if driver.identity().is_dummy {
        format!("Save Replay ({}s)", r.replay_seconds)
    } else {
        "Capture Upright Snapshot".to_string()
    };

    StackPanel::new().spacing(16.0).children((
        card(Grid::new().columns([GridLength::Auto, GridLength::Auto, GridLength::Star(1.0)]).column_spacing(8.0).children((
            Button::new().content(rec_btn_label).style(ButtonStyle::Accent).on_click(ctx.message(Message::ToggleRecording)),
            Button::new().content(snap_btn_label).on_click(ctx.message(Message::SaveReplay)).grid_column(1),
            tile(TextBlock::new().text(format!("Output  →  {}", r.output_dir)).foreground(theme::TEXT_SECONDARY)).grid_column(2),
        ))),
        Grid::new().column_spacing(16.0).columns([GridLength::Star(1.0), GridLength::Star(1.0)]).children((
            card(StackPanel::new().spacing(8.0).children((
                section_title("Video Encoding"),
                TextBlock::new().text("Resolution").foreground(theme::TEXT_SECONDARY),
                res_row,
                TextBlock::new().text("Frame Rate").foreground(theme::TEXT_SECONDARY),
                fps_row,
                TextBlock::new().text("Codec").foreground(theme::TEXT_SECONDARY),
                codec_row,
                TextBlock::new().text(format!("Video Bitrate  {} Mbps", r.bitrate_mbps)).foreground(theme::TEXT_PRIMARY),
                Slider::new().minimum(8.0).maximum(50.0).value(r.bitrate_mbps as f64).step_frequency(1.0).on_value_changed(ctx.callback(|v: f64| Message::RecordBitrate(v))),
            ))),
            card(StackPanel::new().spacing(8.0).children((
                section_title("Audio, Replay Buffer & Hotkeys"),
                TextBlock::new().text("Audio Source").foreground(theme::TEXT_SECONDARY),
                audio_row,
                StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
                    TextBlock::new().text("Instant Replay Buffer").foreground(theme::TEXT_PRIMARY).vertical_alignment(VerticalAlignment::Center),
                    ToggleSwitch::new().is_on(r.instant_replay).on_toggled(ctx.callback(|v: bool| Message::RecordReplay(v))),
                )),
                replay_row,
                section_title("Capture Hotkeys"),
                tile(TextBlock::new().text("Toggle Recording  —  Alt + R").foreground(theme::TEXT_SECONDARY)),
                tile(TextBlock::new().text("Save Instant Replay  —  Alt + S").foreground(theme::TEXT_SECONDARY)),
                tile(TextBlock::new().text("Mute Microphone  —  Alt + M").foreground(theme::TEXT_SECONDARY)),
            ))).grid_column(1),
        )),
        card(StackPanel::new().spacing(10.0).children((section_title("Recent Captures"), clips_grid))),
    )).into()
}

fn metric_toggle(name: &'static str, label: &str, value: bool, ctx: &mut ViewContext<crate::RMaxApp>) -> StackPanel {
    StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
        TextBlock::new().text(label).foreground(theme::TEXT_PRIMARY).width(180.0).vertical_alignment(VerticalAlignment::Center),
        ToggleSwitch::new().is_on(value).on_toggled(ctx.callback(move |v: bool| Message::OverlayMetric(name, v))),
    ))
}

fn overlay(ui: &UiState, _driver: &dyn GpuDriver, ctx: &mut ViewContext<crate::RMaxApp>) -> View {
    let o = &ui.overlay_draft;

    let pos_grid = StackPanel::new().spacing(6.0).children((
        StackPanel::new().orientation(Orientation::Horizontal).spacing(6.0).children((
            action_button("Top-Left", o.position == OverlayPosition::TopLeft, Message::OverlayPosition(OverlayPosition::TopLeft), ctx),
            action_button("Top-Center", o.position == OverlayPosition::TopCenter, Message::OverlayPosition(OverlayPosition::TopCenter), ctx),
            action_button("Top-Right", o.position == OverlayPosition::TopRight, Message::OverlayPosition(OverlayPosition::TopRight), ctx),
        )),
        StackPanel::new().orientation(Orientation::Horizontal).spacing(6.0).children((
            action_button("Mid-Left", o.position == OverlayPosition::MiddleLeft, Message::OverlayPosition(OverlayPosition::MiddleLeft), ctx),
            action_button("Center", o.position == OverlayPosition::Center, Message::OverlayPosition(OverlayPosition::Center), ctx),
            action_button("Mid-Right", o.position == OverlayPosition::MiddleRight, Message::OverlayPosition(OverlayPosition::MiddleRight), ctx),
        )),
        StackPanel::new().orientation(Orientation::Horizontal).spacing(6.0).children((
            action_button("Bottom-Left", o.position == OverlayPosition::BottomLeft, Message::OverlayPosition(OverlayPosition::BottomLeft), ctx),
            action_button("Bottom-Center", o.position == OverlayPosition::BottomCenter, Message::OverlayPosition(OverlayPosition::BottomCenter), ctx),
            action_button("Bottom-Right", o.position == OverlayPosition::BottomRight, Message::OverlayPosition(OverlayPosition::BottomRight), ctx),
        )),
    ));

    let layout_row = StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
        action_button("Compact Row", o.layout == OverlayLayout::CompactRow, Message::OverlayLayout(OverlayLayout::CompactRow), ctx),
        action_button("Vertical Stack", o.layout == OverlayLayout::VerticalStack, Message::OverlayLayout(OverlayLayout::VerticalStack), ctx),
        action_button("Minimal FPS", o.layout == OverlayLayout::MinimalFps, Message::OverlayLayout(OverlayLayout::MinimalFps), ctx),
    ));

    let preview_text = {
        let mut parts: Vec<String> = Vec::new();
        if o.show_fps { parts.push("61 FPS".into()); }
        if o.show_1pct_low { parts.push("1% 54".into()); }
        if o.show_gpu_load { parts.push("GPU 68%".into()); }
        if o.show_clock { parts.push("850 MHz".into()); }
        if o.show_temp { parts.push("54°C".into()); }
        if o.show_power { parts.push("3.4W".into()); }
        if parts.is_empty() { "RMax".into() } else if o.layout == OverlayLayout::VerticalStack { parts.join("\n") } else { parts.join("  •  ") }
    };

    let (h_align, v_align) = match o.position {
        OverlayPosition::TopLeft => (HorizontalAlignment::Left, VerticalAlignment::Top),
        OverlayPosition::TopCenter => (HorizontalAlignment::Center, VerticalAlignment::Top),
        OverlayPosition::TopRight => (HorizontalAlignment::Right, VerticalAlignment::Top),
        OverlayPosition::MiddleLeft => (HorizontalAlignment::Left, VerticalAlignment::Center),
        OverlayPosition::Center => (HorizontalAlignment::Center, VerticalAlignment::Center),
        OverlayPosition::MiddleRight => (HorizontalAlignment::Right, VerticalAlignment::Center),
        OverlayPosition::BottomLeft => (HorizontalAlignment::Left, VerticalAlignment::Bottom),
        OverlayPosition::BottomCenter => (HorizontalAlignment::Center, VerticalAlignment::Bottom),
        OverlayPosition::BottomRight => (HorizontalAlignment::Right, VerticalAlignment::Bottom),
    };

    let preview = Border::new()
        .background(theme::BG_BASE)
        .corner_radius(CornerRadius::uniform(8.0))
        .height(280.0)
        .padding(Thickness::uniform(14.0))
        .content(
            Border::new()
                .background(Color::argb(((o.opacity_pct as f32 / 100.0) * 235.0) as u8, 16, 19, 25))
                .corner_radius(CornerRadius::uniform(6.0))
                .padding(Thickness::xy(12.0, 8.0))
                .horizontal_alignment(h_align)
                .vertical_alignment(v_align)
                .content(TextBlock::new().text(preview_text).font_size(12.0).foreground(theme::TEXT_PRIMARY)),
        );

    StackPanel::new().spacing(16.0).children((
        card(Grid::new().columns([GridLength::Star(1.0), GridLength::Auto]).children((
            StackPanel::new().spacing(4.0).children((
                section_title("In-Game FPS & Telemetry HUD"),
                TextBlock::new().text("Toggle HUD inside Vulkan / OpenGL ES apps with Alt + O").foreground(theme::TEXT_SECONDARY),
            )).grid_column(0),
            StackPanel::new().orientation(Orientation::Horizontal).spacing(8.0).children((
                TextBlock::new().text(if o.enabled { "Overlay Active" } else { "Overlay Off" }).foreground(theme::ACCENT_EMERALD).vertical_alignment(VerticalAlignment::Center),
                ToggleSwitch::new().is_on(o.enabled).on_toggled(ctx.callback(|v: bool| Message::OverlayEnabled(v))),
            )).grid_column(1),
        ))),
        Grid::new().column_spacing(16.0).columns([GridLength::Star(1.0), GridLength::Star(1.0)]).children((
            card(StackPanel::new().spacing(8.0).children((
                section_title("Screen Anchor"),
                pos_grid,
                section_title("HUD Metrics"),
                metric_toggle("fps", "FPS Counter", o.show_fps, ctx),
                metric_toggle("1pct", "1% Low FPS", o.show_1pct_low, ctx),
                metric_toggle("frametime", "Frame Time Graph", o.show_frametime_graph, ctx),
                metric_toggle("load", "GPU Load (%)", o.show_gpu_load, ctx),
                metric_toggle("clock", "Core Clock (MHz)", o.show_clock, ctx),
                metric_toggle("temp", "Temperature (°C)", o.show_temp, ctx),
                metric_toggle("power", "Power Draw (W)", o.show_power, ctx),
                section_title("Layout & Opacity"),
                layout_row,
                TextBlock::new().text(format!("Background Opacity  {}%", o.opacity_pct)).foreground(theme::TEXT_SECONDARY),
                Slider::new().minimum(0.0).maximum(100.0).value(o.opacity_pct as f64).step_frequency(1.0).on_value_changed(ctx.callback(|v: f64| Message::OverlayOpacity(v))),
            ))),
            card(StackPanel::new().spacing(10.0).children((
                section_title("Live HUD Preview (16:9 Viewport)"),
                {
                    let preview_view: View = if o.enabled { preview.into() } else { Border::new().background(theme::BG_BASE).corner_radius(CornerRadius::uniform(8.0)).height(280.0).content(TextBlock::new().text("Overlay disabled").foreground(theme::TEXT_MUTED).horizontal_alignment(HorizontalAlignment::Center).vertical_alignment(VerticalAlignment::Center)).into() };
                    preview_view
                },
            ))).grid_column(1),
        )),
    )).into()
}

fn about(driver: &dyn GpuDriver) -> View {
    let id = driver.identity();
    let rows: [(&str, String); 5] = [
        ("Target GPU", id.model.clone()),
        ("Architecture", id.architecture.clone()),
        ("Kernel Interface", id.driver_interface.clone()),
        ("Device Node", id.device_node.clone()),
        ("Backend Mode", if id.is_dummy { "Dummy Simulation".to_string() } else { "Live Hardware".to_string() }),
    ];

    let mut info_views: Vec<KeyedView> = Vec::new();
    let mut info_rows: Vec<GridLength> = Vec::new();
    for (i, (k, v)) in rows.into_iter().enumerate() {
        info_rows.push(GridLength::Auto);
        let row = tile(Grid::new().columns([GridLength::Star(1.0), GridLength::Auto]).grid_row(i as i32).children((
            TextBlock::new().text(k).foreground(theme::TEXT_MUTED).font_size(12.0).grid_column(0),
            TextBlock::new().text(v).foreground(theme::TEXT_PRIMARY).font_size(12.0).grid_column(1),
        )));
        info_views.push(KeyedView::new(format!("r{i}"), row));
    }

    StackPanel::new().spacing(16.0).children((
        card(StackPanel::new().spacing(4.0).children((
            TextBlock::new().text("RMax").font_size(28.0).foreground(theme::TEXT_PRIMARY),
            TextBlock::new().text("by rennsproject  •  v0.1.0").font_size(13.0).foreground(theme::TEXT_SECONDARY),
        ))),
        card(StackPanel::new().spacing(10.0).children((
            section_title("Driver & Runtime"),
            Grid::new().rows(info_rows).row_spacing(8.0).keyed_children(info_views),
        ))),
    )).into()
}








