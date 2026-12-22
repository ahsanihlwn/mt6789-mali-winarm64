use super::*;
use std::ffi::{c_void, CString};
use std::fs::{self, File};
use std::io::{BufWriter, Seek, SeekFrom, Write};
use std::path::{Path, PathBuf};
use std::process::{Command, Stdio};
use std::sync::atomic::{AtomicBool, AtomicU64, Ordering};
use std::sync::Arc;
use std::thread::{self, JoinHandle};
use std::time::{Instant, SystemTime, UNIX_EPOCH};

// =========================================================================
// Win32 dynamic loader FFI (zero extra crates required)
// =========================================================================
#[link(name = "kernel32")]
extern "system" {
    fn LoadLibraryW(lpLibFileName: *const u16) -> *mut c_void;
    fn FreeLibrary(hLibModule: *mut c_void) -> i32;
    fn GetProcAddress(hModule: *mut c_void, lpProcName: *const u8) -> *const c_void;
}

// =========================================================================
// MaliControl.dll C ABI structs (matches Tools/MaliControlSDK/include/MaliControl.h)
// =========================================================================
const MALI_CTRL_PROFILE_AUTO: u32 = 0;
const MALI_CTRL_PROFILE_POWERSAVE: u32 = 1;
const MALI_CTRL_PROFILE_BALANCED: u32 = 2;
const MALI_CTRL_PROFILE_PERFORMANCE: u32 = 3;
const MALI_CTRL_PROFILE_CUSTOM: u32 = 4;

const MALI_CTRL_CAP_DVFS_TUNING: u32 = 1 << 0;
const MALI_CTRL_CAP_NATIVE_CAPTURE: u32 = 1 << 2;
const MALI_CTRL_CAP_STOCK_1100_OPTIN: u32 = 1 << 5;
const MALI_CTRL_FLAG_OC_ENABLE: u32 = 1 << 0;

const MALI_CAPTURE_FLAG_ASPECT_FIT: u32 = 1 << 1;
const MALI_CAPTURE_FMT_ABGR8888: u32 = 1;

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct MaliCtrlHardwareInfo {
    gpu_id: u32,
    shader_cores: u32,
    l2_slices: u32,
    l2_slice_kib: u32,
    capabilities: u32,
    hw_min_clock_hz: u32,
    hw_max_clock_hz: u32,
    max_mem_bandwidth_bps: u64,
    temp_warn_c: f32,
    temp_max_c: f32,
    gpu_architecture: [u16; 32],
    bios_version: [u16; 32],
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct MaliCtrlTelemetry {
    gpu_clock_mhz: u32,
    gpu_selected_mhz: u32,
    gpu_max_clock_mhz: u32,
    voltage_mv: u32,
    voltage_max_mv: u32,
    mem_clock_mhz: u32,
    mem_max_clock_mhz: u32,
    die_temp_c: f32,
    gpu_utilization_pct: f32,
    queued_hardware_jobs: u32,
    dvfs_armed: u32,
    dvfs_ups: u32,
    dvfs_downs: u32,
    jobs_completed: u32,
    jobs_faulted: u32,
    resets: u32,
    present_ok: u32,
    vsync_count: u32,
    compositor_completed: u64,
}

#[repr(C)]
#[derive(Clone, Copy, Default)]
struct MaliCtrlTuningConfig {
    profile: u32,
    min_clock_hz: u32,
    max_clock_hz: u32,
    thermal_limit_deci_c: u32,
    scaling_pref: u32,
    flags: u32,
}

#[repr(C)]
#[derive(Clone, Copy)]
struct MaliCtrlCapturedFrame {
    data: *const u8,
    slot_index: u32,
    width: u32,
    height: u32,
    pitch: u32,
    pixel_format: u32,
    uv_offset: u32,
    frame_seq: u64,
    qpc_timestamp: u64,
}

impl Default for MaliCtrlCapturedFrame {
    fn default() -> Self {
        Self {
            data: std::ptr::null(),
            slot_index: 0,
            width: 0,
            height: 0,
            pitch: 0,
            pixel_format: 0,
            uv_offset: 0,
            frame_seq: 0,
            qpc_timestamp: 0,
        }
    }
}

type FnOpen = unsafe extern "C" fn() -> *mut c_void;
type FnClose = unsafe extern "C" fn(*mut c_void);
type FnQueryHw = unsafe extern "C" fn(*mut c_void, *mut MaliCtrlHardwareInfo) -> i32;
type FnQueryTel = unsafe extern "C" fn(*mut c_void, *mut MaliCtrlTelemetry) -> i32;
type FnGetTuning = unsafe extern "C" fn(*mut c_void, *mut MaliCtrlTuningConfig) -> i32;
type FnSetTuning =
    unsafe extern "C" fn(*mut c_void, *const MaliCtrlTuningConfig, *mut MaliCtrlTuningConfig) -> i32;
type FnResetTuning = unsafe extern "C" fn(*mut c_void, *mut MaliCtrlTuningConfig) -> i32;
type FnCapStart = unsafe extern "C" fn(*mut c_void, u32, u32, u32, u32, u32) -> i32;
type FnCapAcquire = unsafe extern "C" fn(*mut c_void, u32, *mut MaliCtrlCapturedFrame) -> i32;
type FnCapRelease = unsafe extern "C" fn(*mut c_void);
type FnCapStop = unsafe extern "C" fn(*mut c_void) -> i32;

struct MaliControlApi {
    module: *mut c_void,
    open: FnOpen,
    close: FnClose,
    query_hw: FnQueryHw,
    query_tel: FnQueryTel,
    get_tuning: FnGetTuning,
    set_tuning: FnSetTuning,
    reset_tuning: FnResetTuning,
    cap_start: Option<FnCapStart>,
    cap_acquire: Option<FnCapAcquire>,
    cap_release: Option<FnCapRelease>,
    cap_stop: Option<FnCapStop>,
}

// MaliControlApi holds immutable function pointers from a loaded process-global DLL.
unsafe impl Send for MaliControlApi {}
unsafe impl Sync for MaliControlApi {}

impl Drop for MaliControlApi {
    fn drop(&mut self) {
        if !self.module.is_null() {
            unsafe {
                FreeLibrary(self.module);
            }
        }
    }
}

fn wide_null(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(std::iter::once(0)).collect()
}

fn decode_utf16_z(buf: &[u16]) -> String {
    let end = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
    String::from_utf16_lossy(&buf[..end]).trim().to_string()
}

unsafe fn load_sym<T: Copy>(module: *mut c_void, name: &str) -> Option<T> {
    let cname = CString::new(name).ok()?;
    let ptr = GetProcAddress(module, cname.as_ptr() as *const u8);
    if ptr.is_null() {
        None
    } else {
        Some(std::mem::transmute_copy(&ptr))
    }
}

impl MaliControlApi {
    fn load() -> Option<Arc<Self>> {
        let mut candidates: Vec<PathBuf> = Vec::new();
        if let Ok(exe) = std::env::current_exe() {
            if let Some(dir) = exe.parent() {
                candidates.push(dir.join("MaliControl.dll"));
                candidates.push(dir.join("x64").join("MaliControl.dll"));
                candidates.push(dir.join("arm64").join("MaliControl.dll"));
            }
        }
        candidates.push(PathBuf::from("MaliControl.dll"));

        let mut module = std::ptr::null_mut();
        for path in candidates {
            let w = wide_null(&path.to_string_lossy());
            let h = unsafe { LoadLibraryW(w.as_ptr()) };
            if !h.is_null() {
                module = h;
                break;
            }
        }
        if module.is_null() {
            return None;
        }

        unsafe {
            let open = match load_sym(module, "MaliCtrlOpen") {
                Some(f) => f,
                None => {
                    FreeLibrary(module);
                    return None;
                }
            };
            let close = match load_sym(module, "MaliCtrlClose") {
                Some(f) => f,
                None => {
                    FreeLibrary(module);
                    return None;
                }
            };
            let query_hw = match load_sym(module, "MaliCtrlQueryHardwareInfo") {
                Some(f) => f,
                None => {
                    FreeLibrary(module);
                    return None;
                }
            };
            let query_tel = match load_sym(module, "MaliCtrlQueryTelemetry") {
                Some(f) => f,
                None => {
                    FreeLibrary(module);
                    return None;
                }
            };
            let get_tuning = match load_sym(module, "MaliCtrlGetTuning") {
                Some(f) => f,
                None => {
                    FreeLibrary(module);
                    return None;
                }
            };
            let set_tuning = match load_sym(module, "MaliCtrlSetTuning") {
                Some(f) => f,
                None => {
                    FreeLibrary(module);
                    return None;
                }
            };
            let reset_tuning = match load_sym(module, "MaliCtrlResetTuning") {
                Some(f) => f,
                None => {
                    FreeLibrary(module);
                    return None;
                }
            };

            Some(Arc::new(Self {
                module,
                open,
                close,
                query_hw,
                query_tel,
                get_tuning,
                set_tuning,
                reset_tuning,
                cap_start: load_sym(module, "MaliCtrlCaptureStart"),
                cap_acquire: load_sym(module, "MaliCtrlCaptureAcquireFrame"),
                cap_release: load_sym(module, "MaliCtrlCaptureReleaseFrame"),
                cap_stop: load_sym(module, "MaliCtrlCaptureStop"),
            }))
        }
    }
}

// =========================================================================
// Native Recording Worker (MaliCapture -> FFmpeg MP4 or lossless RIFF AVI)
// =========================================================================
struct RecordingJob {
    stop_flag: Arc<AtomicBool>,
    frames_written: Arc<AtomicU64>,
    started_at: Instant,
    output_path: PathBuf,
    spec_label: String,
    handle: Option<JoinHandle<()>>,
}

fn resolve_capture_dims(res: &str) -> (u32, u32) {
    match res {
        "720p" => (1280, 720),
        "1080p" => (1920, 1080),
        "1440p" | "Native" => (1920, 1200),
        _ => (1920, 1200),
    }
}

fn default_output_dir() -> PathBuf {
    if let Ok(profile) = std::env::var("USERPROFILE") {
        PathBuf::from(profile).join("Videos").join("RMax")
    } else {
        PathBuf::from("C:\\Videos\\RMax")
    }
}

fn unix_stamp() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0)
}

fn find_ffmpeg() -> Option<PathBuf> {
    if let Ok(exe) = std::env::current_exe() {
        if let Some(dir) = exe.parent() {
            let local = dir.join("ffmpeg.exe");
            if local.is_file() {
                return Some(local);
            }
        }
    }
    if Command::new("ffmpeg")
        .arg("-version")
        .stdout(Stdio::null())
        .stderr(Stdio::null())
        .status()
        .map(|s| s.success())
        .unwrap_or(false)
    {
        return Some(PathBuf::from("ffmpeg"));
    }
    None
}

fn write_bmp_bgra(path: &Path, width: u32, height: u32, pitch: u32, data: &[u8]) -> std::io::Result<()> {
    let row_bytes = (width as usize) * 3;
    let pad = (4 - (row_bytes % 4)) % 4;
    let img_bytes = (row_bytes + pad) * (height as usize);
    let file_size = 54 + img_bytes;

    let mut f = BufWriter::new(File::create(path)?);
    let mut hdr = [0u8; 54];
    hdr[0] = b'B';
    hdr[1] = b'M';
    hdr[2..6].copy_from_slice(&(file_size as u32).to_le_bytes());
    hdr[10..14].copy_from_slice(&54u32.to_le_bytes());
    hdr[14..18].copy_from_slice(&40u32.to_le_bytes());
    hdr[18..22].copy_from_slice(&(width as i32).to_le_bytes());
    hdr[22..26].copy_from_slice(&(-(height as i32)).to_le_bytes()); // top-down DIB
    hdr[26..28].copy_from_slice(&1u16.to_le_bytes());
    hdr[28..30].copy_from_slice(&24u16.to_le_bytes());
    hdr[34..38].copy_from_slice(&(img_bytes as u32).to_le_bytes());
    f.write_all(&hdr)?;

    let mut row = vec![0u8; row_bytes + pad];
    for y in 0..(height as usize) {
        let src_off = y * (pitch as usize);
        if src_off + (width as usize) * 4 > data.len() {
            break;
        }
        let src = &data[src_off..src_off + (width as usize) * 4];
        for x in 0..(width as usize) {
            row[x * 3] = src[x * 4];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 2];
        }
        f.write_all(&row)?;
    }
    f.flush()
}

/// Zero-dependency RIFF AVI (uncompressed 24-bit BGR, bottom-up) writer
/// playable natively in Windows Media Player / Movies & TV / VLC / FFmpeg.
struct SimpleAviWriter {
    file: BufWriter<File>,
    width: u32,
    height: u32,
    fps: u32,
    frame_size: u32,
    frames: u32,
    offsets: Vec<u32>,
    movi_list_pos: u64,
    row_buf: Vec<u8>,
}

impl SimpleAviWriter {
    fn create(path: &Path, width: u32, height: u32, fps: u32) -> std::io::Result<Self> {
        let mut f = BufWriter::new(File::create(path)?);
        let row_bytes = (width as usize) * 3;
        let pad = (4 - (row_bytes % 4)) % 4;
        let stride = row_bytes + pad;
        let frame_size = (stride * (height as usize)) as u32;

        // Reserve 224 bytes for RIFF + hdrl + movi header, patched on finish()
        f.write_all(&[0u8; 224])?;
        Ok(Self {
            file: f,
            width,
            height,
            fps: fps.clamp(1, 60),
            frame_size,
            frames: 0,
            offsets: Vec::new(),
            movi_list_pos: 212,
            row_buf: vec![0u8; stride],
        })
    }

    fn write_bgra_frame(&mut self, pitch: u32, data: &[u8]) -> std::io::Result<()> {
        // Cap single AVI at ~1.8 GiB so standard 32-bit RIFF AVI never overflows 2 GiB
        if (self.frames as u64 + 1) * (self.frame_size as u64 + 8) > 1_800_000_000 {
            return Ok(());
        }
        let chunk_off = (self.frames as u64) * (self.frame_size as u64 + 8) + 4;
        self.offsets.push(chunk_off as u32);
        self.file.write_all(b"00dc")?;
        self.file.write_all(&self.frame_size.to_le_bytes())?;

        // Standard BI_RGB AVI frames are bottom-up BGR24
        for y in (0..(self.height as usize)).rev() {
            let src_off = y * (pitch as usize);
            if src_off + (self.width as usize) * 4 <= data.len() {
                let src = &data[src_off..src_off + (self.width as usize) * 4];
                for x in 0..(self.width as usize) {
                    self.row_buf[x * 3] = src[x * 4];
                    self.row_buf[x * 3 + 1] = src[x * 4 + 1];
                    self.row_buf[x * 3 + 2] = src[x * 4 + 2];
                }
            }
            self.file.write_all(&self.row_buf)?;
        }
        self.frames += 1;
        Ok(())
    }

    fn finish(mut self) -> std::io::Result<()> {
        let movi_end = self.file.stream_position()?;
        let movi_size = (movi_end - (self.movi_list_pos + 8)) as u32;

        // Write idx1 index chunk so seeking works in Windows Media Player
        let idx1_size = (self.offsets.len() * 16) as u32;
        self.file.write_all(b"idx1")?;
        self.file.write_all(&idx1_size.to_le_bytes())?;
        for &off in &self.offsets {
            self.file.write_all(b"00dc")?;
            self.file.write_all(&0x10u32.to_le_bytes())?; // AVIIF_KEYFRAME
            self.file.write_all(&off.to_le_bytes())?;
            self.file.write_all(&self.frame_size.to_le_bytes())?;
        }
        let file_end = self.file.stream_position()?;
        let riff_size = (file_end - 8) as u32;

        // Patch 224-byte AVI header at start of file
        let mut h = Vec::with_capacity(224);
        let us_per_frame = 1_000_000u32 / self.fps.max(1);
        let max_bps = self.frame_size.saturating_mul(self.fps);
        h.extend_from_slice(b"RIFF");
        h.extend_from_slice(&riff_size.to_le_bytes());
        h.extend_from_slice(b"AVI ");
        // LIST hdrl (size = 192: 4 + 64 + 124 = 192)
        h.extend_from_slice(b"LIST");
        h.extend_from_slice(&192u32.to_le_bytes());
        h.extend_from_slice(b"hdrl");
        // avih (56 bytes)
        h.extend_from_slice(b"avih");
        h.extend_from_slice(&56u32.to_le_bytes());
        h.extend_from_slice(&us_per_frame.to_le_bytes());
        h.extend_from_slice(&max_bps.to_le_bytes());
        h.extend_from_slice(&0u32.to_le_bytes());
        h.extend_from_slice(&0x10u32.to_le_bytes()); // AVIF_HASINDEX
        h.extend_from_slice(&self.frames.to_le_bytes());
        h.extend_from_slice(&0u32.to_le_bytes());
        h.extend_from_slice(&1u32.to_le_bytes()); // streams
        h.extend_from_slice(&self.frame_size.to_le_bytes());
        h.extend_from_slice(&self.width.to_le_bytes());
        h.extend_from_slice(&self.height.to_le_bytes());
        h.extend_from_slice(&[0u8; 16]);
        // LIST strl (size = 116: 4 + 64 + 48 = 116)
        h.extend_from_slice(b"LIST");
        h.extend_from_slice(&116u32.to_le_bytes());
        h.extend_from_slice(b"strl");
        // strh (56 bytes)
        h.extend_from_slice(b"strh");
        h.extend_from_slice(&56u32.to_le_bytes());
        h.extend_from_slice(b"vids");
        h.extend_from_slice(b"DIB ");
        h.extend_from_slice(&0u32.to_le_bytes());
        h.extend_from_slice(&0u32.to_le_bytes());
        h.extend_from_slice(&0u32.to_le_bytes());
        h.extend_from_slice(&1u32.to_le_bytes()); // scale
        h.extend_from_slice(&self.fps.to_le_bytes()); // rate
        h.extend_from_slice(&0u32.to_le_bytes());
        h.extend_from_slice(&self.frames.to_le_bytes());
        h.extend_from_slice(&self.frame_size.to_le_bytes());
        h.extend_from_slice(&0u32.to_le_bytes());
        h.extend_from_slice(&0u32.to_le_bytes());
        h.extend_from_slice(&0u16.to_le_bytes());
        h.extend_from_slice(&0u16.to_le_bytes());
        h.extend_from_slice(&(self.width as u16).to_le_bytes());
        h.extend_from_slice(&(self.height as u16).to_le_bytes());
        // strf BITMAPINFOHEADER (40 bytes)
        h.extend_from_slice(b"strf");
        h.extend_from_slice(&40u32.to_le_bytes());
        h.extend_from_slice(&40u32.to_le_bytes());
        h.extend_from_slice(&(self.width as i32).to_le_bytes());
        h.extend_from_slice(&(self.height as i32).to_le_bytes());
        h.extend_from_slice(&1u16.to_le_bytes());
        h.extend_from_slice(&24u16.to_le_bytes());
        h.extend_from_slice(&0u32.to_le_bytes()); // BI_RGB
        h.extend_from_slice(&self.frame_size.to_le_bytes());
        h.extend_from_slice(&0i32.to_le_bytes());
        h.extend_from_slice(&0i32.to_le_bytes());
        h.extend_from_slice(&0u32.to_le_bytes());
        h.extend_from_slice(&0u32.to_le_bytes());
        // LIST movi (12 bytes at offset 212..224)
        h.extend_from_slice(b"LIST");
        h.extend_from_slice(&movi_size.to_le_bytes());
        h.extend_from_slice(b"movi");
        debug_assert_eq!(h.len(), 224);

        self.file.seek(SeekFrom::Start(0))?;
        self.file.write_all(&h)?;
        self.file.flush()
    }
}

// =========================================================================
// Live MaliWddmDriver Implementation
// =========================================================================
pub struct MaliWddmDriver {
    api: Arc<MaliControlApi>,
    session: *mut c_void,
    hw: MaliCtrlHardwareInfo,
    identity: GpuIdentity,
    telemetry: GpuTelemetry,
    tuning: TuningConfig,
    record: RecordConfig,
    overlay: OverlayConfig,
    detector: GameDetectorConfig,
    games: Vec<GameProfile>,
    opp_points: Vec<(u32, u32)>,
    clips: Vec<CaptureClip>,
    active_recording: Option<RecordingJob>,
    last_present_ok: Option<u32>,
    last_tick_time: Instant,
    last_voltage_mv: u32,
    last_jobs_completed: u32,
    last_jobs_faulted: u32,
}

impl Drop for MaliWddmDriver {
    fn drop(&mut self) {
        self.stop_recording_internal();
        if !self.session.is_null() {
            unsafe {
                (self.api.close)(self.session);
            }
            self.session = std::ptr::null_mut();
        }
    }
}

impl MaliWddmDriver {
    pub fn open() -> Option<Self> {
        let api = MaliControlApi::load()?;
        let session = unsafe { (api.open)() };
        if session.is_null() {
            return None;
        }

        let mut hw = MaliCtrlHardwareInfo::default();
        if unsafe { (api.query_hw)(session, &mut hw) } == 0 {
            unsafe { (api.close)(session) };
            return None;
        }

        let mut tel_raw = MaliCtrlTelemetry::default();
        unsafe {
            (api.query_tel)(session, &mut tel_raw);
        }

        let min_mhz = (hw.hw_min_clock_hz / 1_000_000).max(390);
        let safe_max_mhz = (hw.hw_max_clock_hz / 1_000_000).max(min_mhz);
        let max_mhz = if (hw.capabilities & MALI_CTRL_CAP_STOCK_1100_OPTIN) != 0 {
            safe_max_mhz.max(1100)
        } else {
            safe_max_mhz
        };
        let cores = hw.shader_cores.max(2);
        let l2_total = hw.l2_slices.max(1) * hw.l2_slice_kib.max(256);
        let arch = decode_utf16_z(&hw.gpu_architecture);
        let bios = decode_utf16_z(&hw.bios_version);

        let model = format!("ARM Mali-G57 MC{}", cores);
        let architecture = if !arch.is_empty() && !bios.is_empty() {
            format!("{} ({}) · {} KiB L2 · 0x{:08X}", arch, bios, l2_total, hw.gpu_id)
        } else {
            format!("Valhall Gen 2 (MT6789) · {} KiB L2 · 0x{:08X}", l2_total, hw.gpu_id)
        };

        let mut cap_tags = Vec::new();
        if (hw.capabilities & MALI_CTRL_CAP_DVFS_TUNING) != 0 {
            cap_tags.push("DVFS");
        }
        if (hw.capabilities & MALI_CTRL_CAP_NATIVE_CAPTURE) != 0 {
            cap_tags.push("MaliCapture");
        }
        if (hw.capabilities & MALI_CTRL_CAP_STOCK_1100_OPTIN) != 0 {
            cap_tags.push("1100MHz Stock Opt-In");
        }
        let driver_interface = if cap_tags.is_empty() {
            "RennsProject Mali WDDM (Telemetry Only)".to_string()
        } else {
            format!("RennsProject Mali WDDM + MaliControl ({})", cap_tags.join(" + "))
        };

        // Authentic MT6789 nominal OPP curve from MtkClockData.h, bounded honestly to KMD HwMaxClockHz
        let full_mt6789_opps: &[(u32, u32)] = &[
            (390, 675),
            (493, 687),
            (596, 693),
            (700, 700),
            (790, 750),
            (857, 781),
            (921, 812),
            (990, 850),
            (1017, 862),
            (1045, 875),
            (1072, 887),
            (1100, 900),
        ];
        let opp_points: Vec<(u32, u32)> = full_mt6789_opps
            .iter()
            .copied()
            .filter(|&(mhz, _)| mhz >= min_mhz && mhz <= max_mhz)
            .collect();

        // Read live tuning from KMD
        let mut kmd_cfg = MaliCtrlTuningConfig::default();
        let has_kmd_tuning = unsafe { (api.get_tuning)(session, &mut kmd_cfg) } != 0;
        let tuning = if has_kmd_tuning {
            Self::from_kmd_tuning(&kmd_cfg, min_mhz, max_mhz, cores)
        } else {
            Self::hardware_preset(TuningPreset::Balanced, min_mhz, max_mhz, cores)
        };

        let out_dir = default_output_dir();
        let _ = fs::create_dir_all(&out_dir);

        let bw_gbs = if hw.max_mem_bandwidth_bps > 0 {
            (hw.max_mem_bandwidth_bps as f64 / 1_000_000_000.0) as f32
        } else {
            0.0
        };

        let mut drv = Self {
            api,
            session,
            hw,
            identity: GpuIdentity {
                model,
                architecture,
                driver_interface,
                api_support: "D3D9Ex SM3.0 · D3D11 (WDDM + DXVK) · D3D12 (vkd3d) · Vulkan 1.3 · OpenGL 4.6 · OpenCL 3.0".to_string(),
                device_node: "ACPI\\SANI0062\\0".to_string(),
                is_dummy: false,
            },
            telemetry: GpuTelemetry {
                utilization_pct: tel_raw.gpu_utilization_pct,
                core_clock_mhz: if tel_raw.gpu_clock_mhz > 0 {
                    tel_raw.gpu_clock_mhz
                } else {
                    tel_raw.gpu_selected_mhz
                },
                temp_celsius: tel_raw.die_temp_c,
                power_watts: 0.0, // Honest: no live GPU wattmeter sensor in KMD
                mem_bandwidth_gbs: bw_gbs,
                fps: 0.0,
                frame_time_ms: 0.0,
                util_history: Vec::with_capacity(64),
                frametime_history: Vec::with_capacity(64),
            },
            tuning,
            record: RecordConfig {
                resolution: "Native".to_string(),
                fps: 30,
                codec: VideoCodec::H264,
                bitrate_mbps: 16,
                audio: AudioSource::SystemOnly,
                instant_replay: false,
                replay_seconds: 15,
                output_dir: out_dir.to_string_lossy().to_string(),
            },
            overlay: OverlayConfig {
                enabled: false,
                position: OverlayPosition::TopLeft,
                layout: OverlayLayout::CompactRow,
                opacity_pct: 82,
                scale_pct: 100,
                show_fps: true,
                show_1pct_low: false,
                show_frametime_graph: false,
                show_gpu_load: true,
                show_clock: true,
                show_temp: true,
                show_power: false,
            },
            detector: GameDetectorConfig {
                enabled: false,
                method: DetectionMethod::ProcessWatcher,
                active_foreground_idx: None,
            },
            games: Vec::new(),
            opp_points,
            clips: Vec::new(),
            active_recording: None,
            last_present_ok: Some(tel_raw.present_ok),
            last_tick_time: Instant::now(),
            last_voltage_mv: tel_raw.voltage_mv,
            last_jobs_completed: tel_raw.jobs_completed,
            last_jobs_faulted: tel_raw.jobs_faulted,
        };
        drv.refresh_clips();
        Some(drv)
    }

    fn min_mhz(&self) -> u32 {
        (self.hw.hw_min_clock_hz / 1_000_000).max(390)
    }

    fn max_mhz(&self) -> u32 {
        let safe_max = (self.hw.hw_max_clock_hz / 1_000_000).max(self.min_mhz());
        if (self.hw.capabilities & MALI_CTRL_CAP_STOCK_1100_OPTIN) != 0 {
            safe_max.max(1100)
        } else {
            safe_max
        }
    }

    fn hardware_preset(preset: TuningPreset, min_mhz: u32, max_mhz: u32, cores: u32) -> TuningConfig {
        let mask = [true, cores >= 2, cores >= 3];
        match preset {
            TuningPreset::Silent => TuningConfig {
                preset,
                min_clock_mhz: min_mhz,
                max_clock_mhz: 545u32.clamp(min_mhz, max_mhz),
                voltage_offset_mv: 0,
                thermal_limit_c: 75,
                power_cap_watts: 0.0,
                governor: DevfreqGovernor::Powersave,
                core_mask: mask,
            },
            TuningPreset::Balanced => TuningConfig {
                preset,
                min_clock_mhz: min_mhz,
                max_clock_mhz: 857u32.clamp(min_mhz, max_mhz),
                voltage_offset_mv: 0,
                thermal_limit_c: 82,
                power_cap_watts: 0.0,
                governor: DevfreqGovernor::SimpleOndemand,
                core_mask: mask,
            },
            TuningPreset::Performance => TuningConfig {
                preset,
                min_clock_mhz: 700u32.clamp(min_mhz, max_mhz),
                max_clock_mhz: 990u32.clamp(min_mhz, max_mhz),
                voltage_offset_mv: 0,
                thermal_limit_c: 90,
                power_cap_watts: 0.0,
                governor: DevfreqGovernor::Performance,
                core_mask: mask,
            },
            TuningPreset::Undervolt | TuningPreset::Custom => TuningConfig {
                preset: TuningPreset::Balanced,
                min_clock_mhz: min_mhz,
                max_clock_mhz: 990u32.clamp(min_mhz, max_mhz),
                voltage_offset_mv: 0,
                thermal_limit_c: 85,
                power_cap_watts: 0.0,
                governor: DevfreqGovernor::SimpleOndemand,
                core_mask: mask,
            },
        }
    }

    fn from_kmd_tuning(k: &MaliCtrlTuningConfig, min_mhz: u32, max_mhz: u32, cores: u32) -> TuningConfig {
        let preset = match k.profile {
            MALI_CTRL_PROFILE_POWERSAVE => TuningPreset::Silent,
            MALI_CTRL_PROFILE_BALANCED => TuningPreset::Balanced,
            MALI_CTRL_PROFILE_PERFORMANCE => TuningPreset::Performance,
            MALI_CTRL_PROFILE_CUSTOM => TuningPreset::Custom,
            _ => TuningPreset::Balanced, // Auto maps to Balanced/Default in RMax UI
        };
        let governor = match k.profile {
            MALI_CTRL_PROFILE_POWERSAVE => DevfreqGovernor::Powersave,
            MALI_CTRL_PROFILE_PERFORMANCE => DevfreqGovernor::Performance,
            _ => DevfreqGovernor::SimpleOndemand,
        };
        TuningConfig {
            preset,
            min_clock_mhz: (k.min_clock_hz / 1_000_000).clamp(min_mhz, max_mhz),
            max_clock_mhz: (k.max_clock_hz / 1_000_000).clamp(min_mhz, max_mhz),
            voltage_offset_mv: 0,
            thermal_limit_c: (k.thermal_limit_deci_c / 10).clamp(60, 95),
            power_cap_watts: 0.0,
            governor,
            core_mask: [true, cores >= 2, cores >= 3],
        }
    }

    fn to_kmd_tuning(&self, cfg: &TuningConfig) -> MaliCtrlTuningConfig {
        let min_mhz = cfg.min_clock_mhz.clamp(self.min_mhz(), self.max_mhz());
        let max_mhz = cfg.max_clock_mhz.clamp(min_mhz, self.max_mhz());
        let oc_optin = max_mhz > 990 && (self.hw.capabilities & MALI_CTRL_CAP_STOCK_1100_OPTIN) != 0;
        let profile = if oc_optin {
            MALI_CTRL_PROFILE_CUSTOM
        } else {
            match cfg.preset {
                TuningPreset::Silent => MALI_CTRL_PROFILE_POWERSAVE,
                TuningPreset::Balanced => MALI_CTRL_PROFILE_BALANCED,
                TuningPreset::Performance => MALI_CTRL_PROFILE_PERFORMANCE,
                TuningPreset::Undervolt => MALI_CTRL_PROFILE_AUTO,
                TuningPreset::Custom => MALI_CTRL_PROFILE_CUSTOM,
            }
        };
        MaliCtrlTuningConfig {
            profile,
            min_clock_hz: min_mhz * 1_000_000,
            max_clock_hz: max_mhz * 1_000_000,
            thermal_limit_deci_c: cfg.thermal_limit_c.clamp(60, 95) * 10,
            scaling_pref: 0,
            flags: if oc_optin { MALI_CTRL_FLAG_OC_ENABLE } else { 0 },
        }
    }

    fn refresh_clips(&mut self) {
        let dir = PathBuf::from(&self.record.output_dir);
        let mut entries: Vec<(SystemTime, CaptureClip)> = Vec::new();
        if let Ok(rd) = fs::read_dir(&dir) {
            for entry in rd.flatten() {
                let path = entry.path();
                if !path.is_file() {
                    continue;
                }
                let ext = path
                    .extension()
                    .and_then(|e| e.to_str())
                    .unwrap_or("")
                    .to_ascii_lowercase();
                if ext != "mp4" && ext != "png" && ext != "avi" && ext != "bmp" {
                    continue;
                }
                let meta = match entry.metadata() {
                    Ok(m) => m,
                    Err(_) => continue,
                };
                let modified = meta.modified().unwrap_or(UNIX_EPOCH);
                let size_mb = (meta.len() as f64 / (1024.0 * 1024.0)) as f32;
                let fname = entry.file_name().to_string_lossy().to_string();
                let spec = match ext.as_str() {
                    "mp4" => "MaliCapture · MF H.264/AAC MP4".to_string(),
                    "png" => "MaliCapture · Lossless 1920x1200 PNG".to_string(),
                    "avi" => "MaliCapture · Lossless AVI".to_string(),
                    _ => "MaliCapture · Upright BMP Snapshot".to_string(),
                };
                entries.push((
                    modified,
                    CaptureClip {
                        filename: fname,
                        duration_label: if ext == "png" || ext == "bmp" {
                            "Screenshot".into()
                        } else {
                            "Video".into()
                        },
                        size_mb,
                        spec_label: spec,
                    },
                ));
            }
        }
        entries.sort_by(|a, b| b.0.cmp(&a.0));
        self.clips = entries.into_iter().take(24).map(|(_, c)| c).collect();
    }

    fn start_recording_internal(&mut self) {
        if self.active_recording.is_some() {
            return;
        }
        if (self.hw.capabilities & MALI_CTRL_CAP_NATIVE_CAPTURE) == 0 {
            return;
        }
        let (Some(cap_start), Some(cap_acquire), Some(cap_release), Some(cap_stop)) = (
            self.api.cap_start,
            self.api.cap_acquire,
            self.api.cap_release,
            self.api.cap_stop,
        ) else {
            return;
        };

        let out_dir = PathBuf::from(&self.record.output_dir);
        let _ = fs::create_dir_all(&out_dir);
        let (w, h) = resolve_capture_dims(&self.record.resolution);
        let fps = self.record.fps.clamp(15, 60);
        let bitrate = self.record.bitrate_mbps.clamp(4, 50);
        let codec = self.record.codec;
        let audio_src = self.record.audio;
        let stamp = unix_stamp();
        let out_path = out_dir.join(format!("rmax_capture_{}.mp4", stamp));
        let spec_label = format!(
            "{}x{} · {} FPS · {} · {}",
            w, h, fps, codec.label(), audio_src.label()
        );

        let stop_flag = Arc::new(AtomicBool::new(false));
        let frames_written = Arc::new(AtomicU64::new(0));
        let stop_bg = Arc::clone(&stop_flag);
        let frames_bg = Arc::clone(&frames_written);
        let api_bg = Arc::clone(&self.api);
        let path_bg = out_path.clone();

        let handle = thread::spawn(move || {
            // Open a dedicated capture session so main telemetry session stays lock-free
            let cap_sess = unsafe { (api_bg.open)() };
            if cap_sess.is_null() {
                return;
            }
            if unsafe { (cap_start)(cap_sess, w, h, fps, 4, MALI_CAPTURE_FLAG_ASPECT_FIT) } == 0 {
                unsafe { (api_bg.close)(cap_sess) };
                return;
            }

            let wasapi = super::media_encoder::WasapiAudioCapturer::start(audio_src);
            if let Ok(mut mf) = super::media_encoder::MfMp4Writer::create(
                &path_bg,
                w,
                h,
                fps,
                bitrate,
                codec,
                wasapi.is_some(),
            ) {
                let mut frame = MaliCtrlCapturedFrame::default();
                while !stop_bg.load(Ordering::Relaxed) {
                    if unsafe { (cap_acquire)(cap_sess, 100, &mut frame) } != 0 {
                        if !frame.data.is_null() && frame.width >= w && frame.height >= h {
                            let slice = unsafe {
                                std::slice::from_raw_parts(
                                    frame.data,
                                    (frame.pitch as usize) * (frame.height as usize),
                                )
                            };
                            let rgb_swap = frame.pixel_format == MALI_CAPTURE_FMT_ABGR8888;
                            if mf.write_bgra_frame(slice, frame.pitch, rgb_swap, frame.qpc_timestamp).is_ok() {
                                frames_bg.fetch_add(1, Ordering::Relaxed);
                            }
                        }
                        unsafe { (cap_release)(cap_sess) };
                    }
                    if let Some(ref audio) = wasapi {
                        let pcm = audio.take_pcm_i16();
                        if !pcm.is_empty() {
                            let _ = mf.write_audio_pcm_i16(&pcm);
                        }
                    }
                }
                if let Some(ref audio) = wasapi {
                    let pcm = audio.take_pcm_i16();
                    if !pcm.is_empty() {
                        let _ = mf.write_audio_pcm_i16(&pcm);
                    }
                }
                drop(wasapi);
                let _ = mf.finish();
            } else if let Some(ff_bin) = find_ffmpeg() {
                drop(wasapi);
                let vcodec = match codec {
                    VideoCodec::H265 => "libx265",
                    _ => "libx264",
                };
                if let Ok(mut child) = Command::new(ff_bin)
                    .args([
                        "-y",
                        "-f", "rawvideo",
                        "-pix_fmt", "bgra",
                        "-s", &format!("{}x{}", w, h),
                        "-r", &fps.to_string(),
                        "-i", "-",
                        "-c:v", vcodec,
                        "-preset", "ultrafast",
                        "-b:v", &format!("{}M", bitrate),
                        "-pix_fmt", "yuv420p",
                        &path_bg.to_string_lossy(),
                    ])
                    .stdin(Stdio::piped())
                    .stdout(Stdio::null())
                    .stderr(Stdio::null())
                    .spawn()
                {
                    if let Some(mut stdin) = child.stdin.take() {
                        let mut frame = MaliCtrlCapturedFrame::default();
                        while !stop_bg.load(Ordering::Relaxed) {
                            if unsafe { (cap_acquire)(cap_sess, 200, &mut frame) } != 0 {
                                if !frame.data.is_null() && frame.pitch >= frame.width * 4 {
                                    let row_bytes = (frame.width * 4) as usize;
                                    let slice = unsafe {
                                        std::slice::from_raw_parts(
                                            frame.data,
                                            (frame.pitch as usize) * (frame.height as usize),
                                        )
                                    };
                                    let mut ok = true;
                                    for y in 0..(frame.height as usize) {
                                        let off = y * (frame.pitch as usize);
                                        if stdin.write_all(&slice[off..off + row_bytes]).is_err() {
                                            ok = false;
                                            break;
                                        }
                                    }
                                    if ok {
                                        frames_bg.fetch_add(1, Ordering::Relaxed);
                                    }
                                }
                                unsafe { (cap_release)(cap_sess) };
                            }
                        }
                    }
                    let _ = child.wait();
                }
            } else {
                drop(wasapi);
                let avi_path = path_bg.with_extension("avi");
                if let Ok(mut avi) = SimpleAviWriter::create(&avi_path, w, h, fps) {
                    let mut frame = MaliCtrlCapturedFrame::default();
                    while !stop_bg.load(Ordering::Relaxed) {
                        if unsafe { (cap_acquire)(cap_sess, 200, &mut frame) } != 0 {
                            if !frame.data.is_null() && frame.width == w && frame.height == h {
                                let slice = unsafe {
                                    std::slice::from_raw_parts(
                                        frame.data,
                                        (frame.pitch as usize) * (frame.height as usize),
                                    )
                                };
                                if avi.write_bgra_frame(frame.pitch, slice).is_ok() {
                                    frames_bg.fetch_add(1, Ordering::Relaxed);
                                }
                            }
                            unsafe { (cap_release)(cap_sess) };
                        }
                    }
                    let _ = avi.finish();
                }
            }

            unsafe {
                (cap_stop)(cap_sess);
                (api_bg.close)(cap_sess);
            }
        });

        self.active_recording = Some(RecordingJob {
            stop_flag,
            frames_written,
            started_at: Instant::now(),
            output_path: out_path,
            spec_label,
            handle: Some(handle),
        });
    }

    pub fn cli_capture_snapshot(&mut self, out_path: &Path, width: u32, height: u32) -> Result<String, String> {
        let (Some(cap_start), Some(cap_acquire), Some(cap_release), Some(cap_stop)) = (
            self.api.cap_start,
            self.api.cap_acquire,
            self.api.cap_release,
            self.api.cap_stop,
        ) else {
            return Err("MaliCapture API unavailable".to_string());
        };
        if let Some(parent) = out_path.parent() {
            if !parent.as_os_str().is_empty() {
                let _ = fs::create_dir_all(parent);
            }
        }
        if unsafe { (cap_start)(self.session, width, height, 30, 2, MALI_CAPTURE_FLAG_ASPECT_FIT) } == 0 {
            return Err("MaliCtrlCaptureStart failed".to_string());
        }
        let mut frame = MaliCtrlCapturedFrame::default();
        let res = if unsafe { (cap_acquire)(self.session, 2500, &mut frame) } != 0 {
            let r = if !frame.data.is_null() && frame.width > 0 && frame.height > 0 {
                let slice = unsafe {
                    std::slice::from_raw_parts(
                        frame.data,
                        (frame.pitch as usize) * (frame.height as usize),
                    )
                };
                let rgb_swap = frame.pixel_format == MALI_CAPTURE_FMT_ABGR8888;
                super::media_encoder::write_png_bgra(
                    out_path,
                    frame.width,
                    frame.height,
                    frame.pitch,
                    slice,
                    rgb_swap,
                )
                .map(|_| format!("SNAPSHOT_PNG_OK {}x{} fmt={} path={}", frame.width, frame.height, frame.pixel_format, out_path.display()))
                .map_err(|e| format!("PNG write failed: {}", e))
            } else {
                Err("Captured frame buffer empty".to_string())
            };
            unsafe { (cap_release)(self.session) };
            r
        } else {
            Err("MaliCtrlCaptureAcquireFrame timed out".to_string())
        };
        unsafe { (cap_stop)(self.session) };
        res
    }

    pub fn cli_record_mp4(
        &mut self,
        out_path: &Path,
        secs: u32,
        width: u32,
        height: u32,
        fps: u32,
        audio_src: AudioSource,
    ) -> Result<String, String> {
        let (Some(cap_start), Some(cap_acquire), Some(cap_release), Some(cap_stop)) = (
            self.api.cap_start,
            self.api.cap_acquire,
            self.api.cap_release,
            self.api.cap_stop,
        ) else {
            return Err("MaliCapture API unavailable".to_string());
        };
        if let Some(parent) = out_path.parent() {
            if !parent.as_os_str().is_empty() {
                let _ = fs::create_dir_all(parent);
            }
        }
        let fps = fps.clamp(15, 60);
        if unsafe { (cap_start)(self.session, width, height, fps, 4, MALI_CAPTURE_FLAG_ASPECT_FIT) } == 0 {
            return Err("MaliCtrlCaptureStart failed".to_string());
        }
        let wasapi = super::media_encoder::WasapiAudioCapturer::start(audio_src);
        let mut mf = match super::media_encoder::MfMp4Writer::create(
            out_path,
            width,
            height,
            fps,
            16,
            VideoCodec::H264,
            wasapi.is_some(),
        ) {
            Ok(w) => w,
            Err(e) => {
                unsafe { (cap_stop)(self.session) };
                return Err(e);
            }
        };

        let start = Instant::now();
        let target = std::time::Duration::from_secs(secs.clamp(1, 300) as u64);
        let mut frames_ok: u64 = 0;
        let mut audio_chunks: u64 = 0;
        let mut frame = MaliCtrlCapturedFrame::default();
        while start.elapsed() < target {
            if unsafe { (cap_acquire)(self.session, 150, &mut frame) } != 0 {
                if !frame.data.is_null() && frame.width >= width && frame.height >= height {
                    let slice = unsafe {
                        std::slice::from_raw_parts(
                            frame.data,
                            (frame.pitch as usize) * (frame.height as usize),
                        )
                    };
                    let rgb_swap = frame.pixel_format == MALI_CAPTURE_FMT_ABGR8888;
                    if mf.write_bgra_frame(slice, frame.pitch, rgb_swap, frame.qpc_timestamp).is_ok() {
                        frames_ok += 1;
                    }
                }
                unsafe { (cap_release)(self.session) };
            }
            if let Some(ref a) = wasapi {
                let pcm = a.take_pcm_i16();
                if !pcm.is_empty() && mf.write_audio_pcm_i16(&pcm).is_ok() {
                    audio_chunks += 1;
                }
            }
        }
        if let Some(ref a) = wasapi {
            let pcm = a.take_pcm_i16();
            if !pcm.is_empty() && mf.write_audio_pcm_i16(&pcm).is_ok() {
                audio_chunks += 1;
            }
        }
        drop(wasapi);
        let fin = mf.finish();
        unsafe { (cap_stop)(self.session) };
        fin?;
        let bytes = fs::metadata(out_path).map(|m| m.len()).unwrap_or(0);
        Ok(format!(
            "RECORD_MP4_OK {}x{}@{}fps codec={} audio={} frames={} audio_chunks={} bytes={} path={}",
            width, height, fps, mf.active_codec_label, mf.has_audio, frames_ok, audio_chunks, bytes, out_path.display()
        ))
    }

    fn stop_recording_internal(&mut self) {
        if let Some(mut job) = self.active_recording.take() {
            job.stop_flag.store(true, Ordering::Relaxed);
            if let Some(h) = job.handle.take() {
                let _ = h.join();
            }
            let elapsed = job.started_at.elapsed().as_secs();
            let frames = job.frames_written.load(Ordering::Relaxed);
            if frames == 0 {
                let _ = fs::remove_file(&job.output_path);
            } else {
                let _ = (elapsed, &job.spec_label);
            }
            self.refresh_clips();
        }
    }
}

impl GpuDriver for MaliWddmDriver {
    fn tick(&mut self, _dt_secs: f32) {
        let now = Instant::now();
        let real_dt = now.duration_since(self.last_tick_time).as_secs_f32().max(0.05);
        self.last_tick_time = now;

        let mut raw = MaliCtrlTelemetry::default();
        if unsafe { (self.api.query_tel)(self.session, &mut raw) } == 0 {
            return;
        }

        self.last_voltage_mv = raw.voltage_mv;
        self.last_jobs_completed = raw.jobs_completed;
        self.last_jobs_faulted = raw.jobs_faulted;

        let clk = if raw.gpu_clock_mhz > 0 {
            raw.gpu_clock_mhz
        } else {
            raw.gpu_selected_mhz
        };
        let util = raw.gpu_utilization_pct.clamp(0.0, 100.0);

        let fps = if let Some(prev_pres) = self.last_present_ok {
            let dp = raw.present_ok.wrapping_sub(prev_pres);
            (dp as f32 / real_dt).clamp(0.0, 120.0)
        } else {
            0.0
        };
        self.last_present_ok = Some(raw.present_ok);
        let ft = if fps >= 0.5 { 1000.0 / fps } else { 0.0 };

        self.telemetry.utilization_pct = util;
        self.telemetry.core_clock_mhz = clk;
        self.telemetry.temp_celsius = raw.die_temp_c;
        self.telemetry.power_watts = 0.0;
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
        let req = self.to_kmd_tuning(&cfg);
        let mut applied = MaliCtrlTuningConfig::default();
        if unsafe { (self.api.set_tuning)(self.session, &req, &mut applied) } != 0 {
            self.tuning = Self::from_kmd_tuning(
                &applied,
                self.min_mhz(),
                self.max_mhz(),
                self.hw.shader_cores.max(2),
            );
        } else {
            self.tuning = cfg;
        }
    }

    fn reset_tuning(&mut self) -> TuningConfig {
        let mut applied = MaliCtrlTuningConfig::default();
        if unsafe { (self.api.reset_tuning)(self.session, &mut applied) } != 0 {
            self.tuning = Self::from_kmd_tuning(
                &applied,
                self.min_mhz(),
                self.max_mhz(),
                self.hw.shader_cores.max(2),
            );
        } else {
            self.tuning = Self::hardware_preset(
                TuningPreset::Balanced,
                self.min_mhz(),
                self.max_mhz(),
                self.hw.shader_cores.max(2),
            );
        }
        self.tuning.clone()
    }

    fn preset_config(&self, preset: TuningPreset) -> TuningConfig {
        Self::hardware_preset(
            preset,
            self.min_mhz(),
            self.max_mhz(),
            self.hw.shader_cores.max(2),
        )
    }

    fn clock_bounds_mhz(&self) -> (u32, u32) {
        (self.min_mhz(), self.max_mhz())
    }

    fn opp_table(&self) -> &[(u32, u32)] {
        &self.opp_points
    }

    fn get_record_config(&self) -> RecordConfig {
        self.record.clone()
    }

    fn set_record_config(&mut self, cfg: RecordConfig) {
        self.record = cfg;
        self.refresh_clips();
    }

    fn is_recording(&self) -> bool {
        self.active_recording.is_some()
    }

    fn recording_elapsed_secs(&self) -> f32 {
        self.active_recording
            .as_ref()
            .map(|r| r.started_at.elapsed().as_secs_f32())
            .unwrap_or(0.0)
    }

    fn toggle_recording(&mut self) {
        if self.active_recording.is_some() {
            self.stop_recording_internal();
        } else {
            self.start_recording_internal();
        }
    }

    fn save_instant_replay(&mut self) {
        // Capture one crisp native 1920x1200 lossless PNG screenshot via native MaliCapture
        if self.active_recording.is_some() {
            return;
        }
        let out_dir = PathBuf::from(&self.record.output_dir);
        let _ = fs::create_dir_all(&out_dir);
        let out_path = out_dir.join(format!("rmax_snapshot_{}.png", unix_stamp()));
        if self.cli_capture_snapshot(&out_path, 1920, 1200).is_ok() {
            self.refresh_clips();
        }
    }

    fn recent_clips(&self) -> &[CaptureClip] {
        &self.clips
    }

    fn delete_clip(&mut self, idx: usize) {
        if idx < self.clips.len() {
            let clip = self.clips.remove(idx);
            let p = PathBuf::from(&self.record.output_dir).join(&clip.filename);
            let _ = fs::remove_file(p);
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
    }

    fn game_profiles(&self) -> &[GameProfile] {
        &self.games
    }

    fn update_game_profile(&mut self, idx: usize, profile: GameProfile) {
        if let Some(slot) = self.games.get_mut(idx) {
            *slot = profile;
        }
    }

    fn add_game_profile(&mut self, profile: GameProfile) {
        self.games.push(profile);
    }

    fn remove_game_profile(&mut self, idx: usize) {
        if idx < self.games.len() {
            self.games.remove(idx);
        }
    }
}
