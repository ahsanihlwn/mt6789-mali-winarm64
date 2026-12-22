//! Zero-dependency Windows inbox media encoders for RMax:
//! - Lossless crisp PNG screenshots via Windows Imaging Component (WIC `windowscodecs.dll`)
//!   with a pure-Rust PNG fallback (guaranteed crisp output even if COM fails).
//! - Real-time H.264 / HEVC `.mp4` video + AAC audio via inbox Windows Media Foundation
//!   (`mfplat.dll` + `mfreadwrite.dll`) using real QPC 100-ns timestamps (no 1.8 GiB cap,
//!   no fixed-FPS speed drift).
//! - Live WASAPI (`mmdevapi.dll`) System Loopback & Microphone capture mixed to 48 kHz
//!   16-bit stereo PCM for AAC encoding.

use super::{AudioSource, VideoCodec};
use std::ffi::{c_void, CString};
use std::fs::File;
use std::io::{BufWriter, Write};
use std::path::Path;
use std::ptr;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex};
use std::thread::{self, JoinHandle};
use std::time::Duration;

// =========================================================================
// Win32 / COM / GUID Primitives
// =========================================================================
#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Guid {
    pub d1: u32,
    pub d2: u16,
    pub d3: u16,
    pub d4: [u8; 8],
}

impl Guid {
    pub const fn new(d1: u32, d2: u16, d3: u16, d4: [u8; 8]) -> Self {
        Self { d1, d2, d3, d4 }
    }
    pub const fn mf_fourcc(fcc: u32) -> Self {
        Self::new(fcc, 0x0000, 0x0010, [0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71])
    }
}

type HResult = i32;
fn succeeded(hr: HResult) -> bool {
    hr >= 0
}

#[link(name = "kernel32")]
extern "system" {
    fn LoadLibraryW(lpLibFileName: *const u16) -> *mut c_void;
    fn GetProcAddress(hModule: *mut c_void, lpProcName: *const u8) -> *const c_void;
    fn QueryPerformanceFrequency(lpFrequency: *mut i64) -> i32;
    fn QueryPerformanceCounter(lpPerformanceCount: *mut i64) -> i32;
}

#[link(name = "ole32")]
extern "system" {
    fn CoInitializeEx(pvReserved: *mut c_void, dwCoInit: u32) -> HResult;
    fn CoUninitialize();
    fn CoCreateInstance(
        rclsid: *const Guid,
        pUnkOuter: *mut c_void,
        dwClsContext: u32,
        riid: *const Guid,
        ppv: *mut *mut c_void,
    ) -> HResult;
    fn CoTaskMemFree(pv: *mut c_void);
}

const COINIT_MULTITHREADED: u32 = 0x0;
const CLSCTX_INPROC_SERVER: u32 = 0x1;
const CLSCTX_ALL: u32 = 0x17;
const GENERIC_WRITE: u32 = 0x4000_0000;

fn wide_null(s: &str) -> Vec<u16> {
    s.encode_utf16().chain(std::iter::once(0)).collect()
}

pub fn qpc_frequency() -> u64 {
    let mut f: i64 = 0;
    unsafe {
        QueryPerformanceFrequency(&mut f);
    }
    if f > 0 { f as u64 } else { 10_000_000 }
}

pub fn qpc_now() -> u64 {
    let mut c: i64 = 0;
    unsafe {
        QueryPerformanceCounter(&mut c);
    }
    c.max(0) as u64
}

#[inline]
unsafe fn vtbl_fn<T: Copy>(obj: *mut c_void, index: usize) -> T {
    let vtbl = *(obj as *const *const *const c_void);
    let f = *vtbl.add(index);
    std::mem::transmute_copy(&f)
}

#[inline]
unsafe fn com_release(obj: *mut c_void) {
    if !obj.is_null() {
        let release: unsafe extern "system" fn(*mut c_void) -> u32 = vtbl_fn(obj, 2);
        release(obj);
    }
}

struct ComGuard {
    inited: bool,
}

impl ComGuard {
    fn init_mta() -> Self {
        let hr = unsafe { CoInitializeEx(ptr::null_mut(), COINIT_MULTITHREADED) };
        // S_OK (0) or S_FALSE (1) means we must balance with CoUninitialize
        Self { inited: hr == 0 || hr == 1 }
    }
}

impl Drop for ComGuard {
    fn drop(&mut self) {
        if self.inited {
            unsafe { CoUninitialize() };
        }
    }
}

// =========================================================================
// 1. Crisp Lossless PNG Screenshot Writer (WIC + Pure-Rust Fallback)
// =========================================================================
const CLSID_WIC_IMAGING_FACTORY: Guid =
    Guid::new(0xcacaf262, 0x9370, 0x4615, [0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a]);
const IID_IWIC_IMAGING_FACTORY: Guid =
    Guid::new(0xec5ec8a9, 0xc395, 0x4314, [0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70]);
const GUID_CONTAINER_FORMAT_PNG: Guid =
    Guid::new(0x1b7cfaf4, 0x713f, 0x473c, [0xbb, 0xcd, 0x61, 0x37, 0x42, 0x5f, 0xae, 0xaf]);
const GUID_WIC_PIXEL_FORMAT_24BPP_BGR: Guid =
    Guid::new(0x6fddc324, 0x4e03, 0x4bfe, [0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0c]);

/// Write a crisp, lossless 24-bit PNG screenshot from BGRA8 (or ABGR8 if `rgb_swap`)
/// scanout pixels. Uses inbox Windows Imaging Component (WIC) for fast zlib compression,
/// with a guaranteed pure-Rust lossless PNG fallback if WIC is unavailable.
pub fn write_png_bgra(
    path: &Path,
    width: u32,
    height: u32,
    pitch: u32,
    data: &[u8],
    rgb_swap: bool,
) -> std::io::Result<()> {
    if width == 0 || height == 0 || (pitch as usize) < (width as usize) * 4 {
        return Err(std::io::Error::new(std::io::ErrorKind::InvalidInput, "Invalid frame dimensions"));
    }
    if write_png_wic(path, width, height, pitch, data, rgb_swap).is_ok() {
        return Ok(());
    }
    write_png_pure_rust(path, width, height, pitch, data, rgb_swap)
}

fn write_png_wic(
    path: &Path,
    width: u32,
    height: u32,
    pitch: u32,
    data: &[u8],
    rgb_swap: bool,
) -> Result<(), HResult> {
    let _com = ComGuard::init_mta();
    let w = width as usize;
    let h = height as usize;
    let bgr_stride = w * 3;
    let mut bgr = vec![0u8; bgr_stride * h];

    for y in 0..h {
        let src_off = y * (pitch as usize);
        if src_off + w * 4 > data.len() {
            break;
        }
        let src = &data[src_off..src_off + w * 4];
        let dst = &mut bgr[y * bgr_stride..(y + 1) * bgr_stride];
        if rgb_swap {
            // Source is RGBA/ABGR -> swap R and B to produce 24bpp BGR
            for x in 0..w {
                dst[x * 3] = src[x * 4 + 2];
                dst[x * 3 + 1] = src[x * 4 + 1];
                dst[x * 3 + 2] = src[x * 4];
            }
        } else {
            for x in 0..w {
                dst[x * 3] = src[x * 4];
                dst[x * 3 + 1] = src[x * 4 + 1];
                dst[x * 3 + 2] = src[x * 4 + 2];
            }
        }
    }

    unsafe {
        let mut factory: *mut c_void = ptr::null_mut();
        let hr = CoCreateInstance(
            &CLSID_WIC_IMAGING_FACTORY,
            ptr::null_mut(),
            CLSCTX_INPROC_SERVER,
            &IID_IWIC_IMAGING_FACTORY,
            &mut factory,
        );
        if !succeeded(hr) || factory.is_null() {
            return Err(hr);
        }

        let mut stream: *mut c_void = ptr::null_mut();
        let mut encoder: *mut c_void = ptr::null_mut();
        let mut frame: *mut c_void = ptr::null_mut();

        let result: Result<(), HResult> = (|| {
            // IWICImagingFactory::CreateStream [14]
            let create_stream: unsafe extern "system" fn(*mut c_void, *mut *mut c_void) -> HResult =
                vtbl_fn(factory, 14);
            let hr = create_stream(factory, &mut stream);
            if !succeeded(hr) { return Err(hr); }

            // IWICStream::InitializeFromFilename [15]
            let init_file: unsafe extern "system" fn(*mut c_void, *const u16, u32) -> HResult =
                vtbl_fn(stream, 15);
            let wpath = wide_null(&path.to_string_lossy());
            let hr = init_file(stream, wpath.as_ptr(), GENERIC_WRITE);
            if !succeeded(hr) { return Err(hr); }

            // IWICImagingFactory::CreateEncoder [8]
            let create_enc: unsafe extern "system" fn(*mut c_void, *const Guid, *const Guid, *mut *mut c_void) -> HResult =
                vtbl_fn(factory, 8);
            let hr = create_enc(factory, &GUID_CONTAINER_FORMAT_PNG, ptr::null(), &mut encoder);
            if !succeeded(hr) { return Err(hr); }

            // IWICBitmapEncoder::Initialize [3] (WICBitmapEncoderNoCache = 2)
            let enc_init: unsafe extern "system" fn(*mut c_void, *mut c_void, u32) -> HResult =
                vtbl_fn(encoder, 3);
            let hr = enc_init(encoder, stream, 2);
            if !succeeded(hr) { return Err(hr); }

            // IWICBitmapEncoder::CreateNewFrame [10]
            let new_frame: unsafe extern "system" fn(*mut c_void, *mut *mut c_void, *mut *mut c_void) -> HResult =
                vtbl_fn(encoder, 10);
            let hr = new_frame(encoder, &mut frame, ptr::null_mut());
            if !succeeded(hr) { return Err(hr); }

            // IWICBitmapFrameEncode::Initialize [3]
            let frame_init: unsafe extern "system" fn(*mut c_void, *mut c_void) -> HResult =
                vtbl_fn(frame, 3);
            let hr = frame_init(frame, ptr::null_mut());
            if !succeeded(hr) { return Err(hr); }

            // IWICBitmapFrameEncode::SetSize [4]
            let set_size: unsafe extern "system" fn(*mut c_void, u32, u32) -> HResult =
                vtbl_fn(frame, 4);
            let hr = set_size(frame, width, height);
            if !succeeded(hr) { return Err(hr); }

            // IWICBitmapFrameEncode::SetPixelFormat [6]
            let set_fmt: unsafe extern "system" fn(*mut c_void, *mut Guid) -> HResult =
                vtbl_fn(frame, 6);
            let mut fmt = GUID_WIC_PIXEL_FORMAT_24BPP_BGR;
            let hr = set_fmt(frame, &mut fmt);
            if !succeeded(hr) { return Err(hr); }

            // IWICBitmapFrameEncode::WritePixels [10]
            let write_px: unsafe extern "system" fn(*mut c_void, u32, u32, u32, *const u8) -> HResult =
                vtbl_fn(frame, 10);
            let hr = write_px(frame, height, bgr_stride as u32, bgr.len() as u32, bgr.as_ptr());
            if !succeeded(hr) { return Err(hr); }

            // IWICBitmapFrameEncode::Commit [12]
            let frame_commit: unsafe extern "system" fn(*mut c_void) -> HResult =
                vtbl_fn(frame, 12);
            let hr = frame_commit(frame);
            if !succeeded(hr) { return Err(hr); }

            // IWICBitmapEncoder::Commit [11]
            let enc_commit: unsafe extern "system" fn(*mut c_void) -> HResult =
                vtbl_fn(encoder, 11);
            let hr = enc_commit(encoder);
            if !succeeded(hr) { return Err(hr); }

            Ok(())
        })();

        com_release(frame);
        com_release(encoder);
        com_release(stream);
        com_release(factory);
        result
    }
}

fn crc32_ieee(bytes: &[u8]) -> u32 {
    let mut crc: u32 = 0xFFFF_FFFF;
    for &b in bytes {
        crc ^= b as u32;
        for _ in 0..8 {
            if (crc & 1) != 0 {
                crc = (crc >> 1) ^ 0xEDB8_8320;
            } else {
                crc >>= 1;
            }
        }
    }
    !crc
}

fn write_png_chunk<W: Write>(w: &mut W, tag: &[u8; 4], payload: &[u8]) -> std::io::Result<()> {
    w.write_all(&(payload.len() as u32).to_be_bytes())?;
    w.write_all(tag)?;
    w.write_all(payload)?;
    let mut crc_buf = Vec::with_capacity(4 + payload.len());
    crc_buf.extend_from_slice(tag);
    crc_buf.extend_from_slice(payload);
    w.write_all(&crc32_ieee(&crc_buf).to_be_bytes())
}

fn write_png_pure_rust(
    path: &Path,
    width: u32,
    height: u32,
    pitch: u32,
    data: &[u8],
    rgb_swap: bool,
) -> std::io::Result<()> {
    let w = width as usize;
    let h = height as usize;
    let raw_row = 1 + w * 3;
    let mut raw = Vec::with_capacity(raw_row * h);
    let mut adler_a: u32 = 1;
    let mut adler_b: u32 = 0;

    for y in 0..h {
        raw.push(0u8); // filter type 0 (None)
        adler_a = (adler_a) % 65521;
        adler_b = (adler_b + adler_a) % 65521;
        let src_off = y * (pitch as usize);
        let row_ok = src_off + w * 4 <= data.len();
        for x in 0..w {
            let (r, g, b) = if row_ok {
                let p = src_off + x * 4;
                if rgb_swap {
                    (data[p], data[p + 1], data[p + 2])
                } else {
                    (data[p + 2], data[p + 1], data[p])
                }
            } else {
                (0, 0, 0)
            };
            for c in [r, g, b] {
                raw.push(c);
                adler_a = (adler_a + c as u32) % 65521;
                adler_b = (adler_b + adler_a) % 65521;
            }
        }
    }

    // Wrap raw scanlines in valid RFC 1950 zlib stream using stored deflate blocks
    let mut zlib = Vec::with_capacity(raw.len() + (raw.len() / 65535 + 1) * 5 + 6);
    zlib.push(0x78);
    zlib.push(0x01);
    let mut pos = 0usize;
    while pos < raw.len() {
        let len = (raw.len() - pos).min(65535);
        let is_last = pos + len == raw.len();
        zlib.push(if is_last { 0x01 } else { 0x00 });
        let l16 = len as u16;
        zlib.extend_from_slice(&l16.to_le_bytes());
        zlib.extend_from_slice(&(!l16).to_le_bytes());
        zlib.extend_from_slice(&raw[pos..pos + len]);
        pos += len;
    }
    let adler = (adler_b << 16) | adler_a;
    zlib.extend_from_slice(&adler.to_be_bytes());

    let mut f = BufWriter::new(File::create(path)?);
    f.write_all(&[137, 80, 78, 71, 13, 10, 26, 10])?;
    let mut ihdr = [0u8; 13];
    ihdr[0..4].copy_from_slice(&width.to_be_bytes());
    ihdr[4..8].copy_from_slice(&height.to_be_bytes());
    ihdr[8] = 8; // 8-bit depth
    ihdr[9] = 2; // truecolor RGB
    write_png_chunk(&mut f, b"IHDR", &ihdr)?;
    write_png_chunk(&mut f, b"IDAT", &zlib)?;
    write_png_chunk(&mut f, b"IEND", &[])?;
    f.flush()
}

// =========================================================================
// 2. WASAPI Audio Capture (System Loopback + Mic -> 48 kHz Stereo PCM16)
// =========================================================================
const CLSID_MM_DEVICE_ENUMERATOR: Guid =
    Guid::new(0xBCDE0395, 0xE52F, 0x467C, [0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E]);
const IID_IMM_DEVICE_ENUMERATOR: Guid =
    Guid::new(0xA95664D2, 0x9614, 0x4F35, [0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6]);
const IID_IAUDIO_CLIENT: Guid =
    Guid::new(0x1CB9AD4C, 0xDBFA, 0x4C32, [0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2]);
const IID_IAUDIO_CAPTURE_CLIENT: Guid =
    Guid::new(0xC8ADBD64, 0xE71E, 0x48A0, [0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17]);

const AUDCLNT_SHAREMODE_SHARED: u32 = 0;
const AUDCLNT_STREAMFLAGS_LOOPBACK: u32 = 0x0002_0000;
const AUDCLNT_BUFFERFLAGS_SILENT: u32 = 0x2;
const WAVE_FORMAT_PCM: u16 = 1;
const WAVE_FORMAT_IEEE_FLOAT: u16 = 3;
const WAVE_FORMAT_EXTENSIBLE: u16 = 0xFFFE;

#[repr(C, packed)]
#[derive(Clone, Copy)]
struct WaveFormatEx {
    w_format_tag: u16,
    n_channels: u16,
    n_samples_per_sec: u32,
    n_avg_bytes_per_sec: u32,
    n_block_align: u16,
    w_bits_per_sample: u16,
    cb_size: u16,
}

#[repr(C, packed)]
#[derive(Clone, Copy)]
struct WaveFormatExtensible {
    fmt: WaveFormatEx,
    valid_bits: u16,
    channel_mask: u32,
    sub_format: Guid,
}

const KSDATAFORMAT_SUBTYPE_IEEE_FLOAT: Guid =
    Guid::new(0x00000003, 0x0000, 0x0010, [0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71]);

struct WasapiEndpoint {
    device: *mut c_void,
    client: *mut c_void,
    capture: *mut c_void,
    sample_rate: u32,
    channels: u16,
    bits: u16,
    is_float: bool,
}

impl WasapiEndpoint {
    unsafe fn open(data_flow: u32, loopback: bool) -> Option<Self> {
        let mut enumerator: *mut c_void = ptr::null_mut();
        let hr = CoCreateInstance(
            &CLSID_MM_DEVICE_ENUMERATOR,
            ptr::null_mut(),
            CLSCTX_ALL,
            &IID_IMM_DEVICE_ENUMERATOR,
            &mut enumerator,
        );
        if !succeeded(hr) || enumerator.is_null() {
            return None;
        }

        // IMMDeviceEnumerator::GetDefaultAudioEndpoint [4] (eRender=0, eCapture=1; eConsole=0)
        let get_default: unsafe extern "system" fn(*mut c_void, u32, u32, *mut *mut c_void) -> HResult =
            vtbl_fn(enumerator, 4);
        let mut device: *mut c_void = ptr::null_mut();
        let hr = get_default(enumerator, data_flow, 0, &mut device);
        com_release(enumerator);
        if !succeeded(hr) || device.is_null() {
            return None;
        }

        // IMMDevice::Activate [3]
        let activate: unsafe extern "system" fn(*mut c_void, *const Guid, u32, *mut c_void, *mut *mut c_void) -> HResult =
            vtbl_fn(device, 3);
        let mut client: *mut c_void = ptr::null_mut();
        let hr = activate(device, &IID_IAUDIO_CLIENT, CLSCTX_ALL, ptr::null_mut(), &mut client);
        if !succeeded(hr) || client.is_null() {
            com_release(device);
            return None;
        }

        // IAudioClient::GetMixFormat [8]
        let get_mix: unsafe extern "system" fn(*mut c_void, *mut *mut WaveFormatEx) -> HResult =
            vtbl_fn(client, 8);
        let mut wf_ptr: *mut WaveFormatEx = ptr::null_mut();
        let hr = get_mix(client, &mut wf_ptr);
        if !succeeded(hr) || wf_ptr.is_null() {
            com_release(client);
            com_release(device);
            return None;
        }

        let wf = *wf_ptr;
        let tag = wf.w_format_tag;
        let channels = wf.n_channels;
        let sample_rate = wf.n_samples_per_sec;
        let bits = wf.w_bits_per_sample;
        let is_float = if tag == WAVE_FORMAT_IEEE_FLOAT {
            true
        } else if tag == WAVE_FORMAT_EXTENSIBLE && wf.cb_size >= 22 {
            let ext = *(wf_ptr as *const WaveFormatExtensible);
            let sub_fmt = ext.sub_format;
            sub_fmt == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT
        } else {
            false
        };

        // IAudioClient::Initialize [3] (100ms buffer = 1_000_000 in 100ns units)
        let init_fn: unsafe extern "system" fn(*mut c_void, u32, u32, i64, i64, *const WaveFormatEx, *const Guid) -> HResult =
            vtbl_fn(client, 3);
        let flags = if loopback { AUDCLNT_STREAMFLAGS_LOOPBACK } else { 0 };
        let hr = init_fn(client, AUDCLNT_SHAREMODE_SHARED, flags, 1_000_000, 0, wf_ptr, ptr::null());
        CoTaskMemFree(wf_ptr as *mut c_void);
        if !succeeded(hr) {
            com_release(client);
            com_release(device);
            return None;
        }

        // IAudioClient::GetService [14]
        let get_svc: unsafe extern "system" fn(*mut c_void, *const Guid, *mut *mut c_void) -> HResult =
            vtbl_fn(client, 14);
        let mut capture: *mut c_void = ptr::null_mut();
        let hr = get_svc(client, &IID_IAUDIO_CAPTURE_CLIENT, &mut capture);
        if !succeeded(hr) || capture.is_null() {
            com_release(client);
            com_release(device);
            return None;
        }

        // IAudioClient::Start [10]
        let start_fn: unsafe extern "system" fn(*mut c_void) -> HResult = vtbl_fn(client, 10);
        if !succeeded(start_fn(client)) {
            com_release(capture);
            com_release(client);
            com_release(device);
            return None;
        }

        Some(Self { device, client, capture, sample_rate, channels, bits, is_float })
    }

    /// Drain all queued packets and append resampled 48 kHz stereo f32 samples into `out`.
    unsafe fn drain_stereo_48k(&self, out: &mut Vec<[f32; 2]>) {
        let next_pkt: unsafe extern "system" fn(*mut c_void, *mut u32) -> HResult =
            vtbl_fn(self.capture, 5);
        let get_buf: unsafe extern "system" fn(*mut c_void, *mut *const u8, *mut u32, *mut u32, *mut u64, *mut u64) -> HResult =
            vtbl_fn(self.capture, 3);
        let rel_buf: unsafe extern "system" fn(*mut c_void, u32) -> HResult =
            vtbl_fn(self.capture, 4);

        let mut pkt_len: u32 = 0;
        while succeeded(next_pkt(self.capture, &mut pkt_len)) && pkt_len > 0 {
            let mut data_ptr: *const u8 = ptr::null();
            let mut frames: u32 = 0;
            let mut flags: u32 = 0;
            let mut dev_pos: u64 = 0;
            let mut qpc_pos: u64 = 0;
            if !succeeded(get_buf(self.capture, &mut data_ptr, &mut frames, &mut flags, &mut dev_pos, &mut qpc_pos)) {
                break;
            }
            let src_frames = frames as usize;
            let ch = self.channels.max(1) as usize;
            let silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data_ptr.is_null();

            // Linear resample to 48000 Hz stereo
            let dst_frames = if self.sample_rate == 48000 || self.sample_rate == 0 {
                src_frames
            } else {
                ((src_frames as u64 * 48000) / self.sample_rate as u64) as usize
            };

            let read_stereo = |idx: usize| -> [f32; 2] {
                if silent || idx >= src_frames {
                    return [0.0, 0.0];
                }
                if self.is_float && self.bits == 32 {
                    let fptr = data_ptr as *const f32;
                    let l = *fptr.add(idx * ch);
                    let r = if ch >= 2 { *fptr.add(idx * ch + 1) } else { l };
                    [l, r]
                } else if !self.is_float && self.bits == 16 {
                    let sptr = data_ptr as *const i16;
                    let l = (*sptr.add(idx * ch)) as f32 / 32768.0;
                    let r = if ch >= 2 { (*sptr.add(idx * ch + 1)) as f32 / 32768.0 } else { l };
                    [l, r]
                } else {
                    [0.0, 0.0]
                }
            };

            if self.sample_rate == 48000 || self.sample_rate == 0 {
                for i in 0..src_frames {
                    out.push(read_stereo(i));
                }
            } else if src_frames > 0 {
                for j in 0..dst_frames {
                    let pos = (j as f64) * (self.sample_rate as f64) / 48000.0;
                    let i0 = (pos as usize).min(src_frames - 1);
                    let i1 = (i0 + 1).min(src_frames - 1);
                    let frac = (pos - (i0 as f64)) as f32;
                    let s0 = read_stereo(i0);
                    let s1 = read_stereo(i1);
                    out.push([s0[0] + (s1[0] - s0[0]) * frac, s0[1] + (s1[1] - s0[1]) * frac]);
                }
            }
            let _ = rel_buf(self.capture, frames);
        }
    }
}

impl Drop for WasapiEndpoint {
    fn drop(&mut self) {
        unsafe {
            if !self.client.is_null() {
                let stop_fn: unsafe extern "system" fn(*mut c_void) -> HResult = vtbl_fn(self.client, 11);
                let _ = stop_fn(self.client);
            }
            com_release(self.capture);
            com_release(self.client);
            com_release(self.device);
        }
    }
}

pub struct WasapiAudioCapturer {
    stop: Arc<AtomicBool>,
    queue: Arc<Mutex<Vec<i16>>>,
    handle: Option<JoinHandle<()>>,
}

impl WasapiAudioCapturer {
    pub fn start(source: AudioSource) -> Option<Self> {
        if source == AudioSource::Muted {
            return None;
        }
        let stop = Arc::new(AtomicBool::new(false));
        let queue = Arc::new(Mutex::new(Vec::<i16>::with_capacity(48000 * 2)));
        let ready = Arc::new(AtomicBool::new(false));
        let ok_flag = Arc::new(AtomicBool::new(false));

        let stop_bg = Arc::clone(&stop);
        let q_bg = Arc::clone(&queue);
        let ready_bg = Arc::clone(&ready);
        let ok_bg = Arc::clone(&ok_flag);

        let handle = thread::spawn(move || {
            let _com = ComGuard::init_mta();
            let sys_ep = unsafe { WasapiEndpoint::open(0, true) };
            let mic_ep = if source == AudioSource::SystemAndMic {
                unsafe { WasapiEndpoint::open(1, false) }
            } else {
                None
            };
            let any_ok = sys_ep.is_some() || mic_ep.is_some();
            ok_bg.store(any_ok, Ordering::Release);
            ready_bg.store(true, Ordering::Release);
            if !any_ok {
                return;
            }

            let mut sys_buf: Vec<[f32; 2]> = Vec::with_capacity(4096);
            let mut mic_buf: Vec<[f32; 2]> = Vec::with_capacity(4096);

            while !stop_bg.load(Ordering::Relaxed) {
                thread::sleep(Duration::from_millis(10));
                sys_buf.clear();
                mic_buf.clear();
                if let Some(ref ep) = sys_ep {
                    unsafe { ep.drain_stereo_48k(&mut sys_buf) };
                }
                if let Some(ref ep) = mic_ep {
                    unsafe { ep.drain_stereo_48k(&mut mic_buf) };
                }
                let n = sys_buf.len().max(mic_buf.len());
                if n == 0 {
                    // Emit 10ms of silence when system render endpoint is idle so AAC audio timeline stays continuous
                    if let Ok(mut q) = q_bg.lock() {
                        if q.len() < 48000 * 4 {
                            let new_len = q.len() + 480 * 2;
                            q.resize(new_len, 0i16);
                        }
                    }
                    continue;
                }
                if let Ok(mut q) = q_bg.lock() {
                    if q.len() < 48000 * 8 {
                        for i in 0..n {
                            let s = sys_buf.get(i).copied().unwrap_or([0.0, 0.0]);
                            let m = mic_buf.get(i).copied().unwrap_or([0.0, 0.0]);
                            let l = (s[0] + m[0]).clamp(-1.0, 1.0);
                            let r = (s[1] + m[1]).clamp(-1.0, 1.0);
                            q.push((l * 32767.0) as i16);
                            q.push((r * 32767.0) as i16);
                        }
                    }
                }
            }
        });

        for _ in 0..50 {
            if ready.load(Ordering::Acquire) {
                break;
            }
            thread::sleep(Duration::from_millis(10));
        }
        if !ok_flag.load(Ordering::Acquire) {
            stop.store(true, Ordering::Relaxed);
            let _ = handle.join();
            return None;
        }
        Some(Self { stop, queue, handle: Some(handle) })
    }

    pub fn take_pcm_i16(&self) -> Vec<i16> {
        if let Ok(mut q) = self.queue.lock() {
            if q.is_empty() {
                Vec::new()
            } else {
                std::mem::take(&mut *q)
            }
        } else {
            Vec::new()
        }
    }
}

impl Drop for WasapiAudioCapturer {
    fn drop(&mut self) {
        self.stop.store(true, Ordering::Relaxed);
        if let Some(h) = self.handle.take() {
            let _ = h.join();
        }
    }
}

// =========================================================================
// 3. Inbox Windows Media Foundation MP4 Writer (H.264 / HEVC + AAC)
// =========================================================================
const MF_VERSION: u32 = 0x0002_0070;
const MF_VIDEO_INTERLACE_PROGRESSIVE: u32 = 2;
const EAVENC_H264_PROFILE_MAIN: u32 = 77;

const MF_MT_MAJOR_TYPE: Guid = Guid::new(0x48eba18e, 0xf8c9, 0x4687, [0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f]);
const MF_MT_SUBTYPE: Guid = Guid::new(0xf7e34c9a, 0x42e8, 0x4714, [0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5]);
const MF_MT_AVG_BITRATE: Guid = Guid::new(0x20332624, 0xfb0d, 0x4d9e, [0xbd, 0x0d, 0xcb, 0xf6, 0x78, 0x6c, 0x10, 0x2e]);
const MF_MT_INTERLACE_MODE: Guid = Guid::new(0xe2724bb8, 0xe676, 0x4806, [0xb4, 0xb2, 0xa8, 0xd6, 0xef, 0xb4, 0x4c, 0xcd]);
const MF_MT_FRAME_SIZE: Guid = Guid::new(0x1652c33d, 0xd6b2, 0x4012, [0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d]);
const MF_MT_FRAME_RATE: Guid = Guid::new(0xc459a2e8, 0x3d2c, 0x4e44, [0xb1, 0x32, 0xfe, 0xe5, 0x15, 0x6c, 0x7b, 0xb0]);
const MF_MT_PIXEL_ASPECT_RATIO: Guid = Guid::new(0xc6376a1e, 0x8d0a, 0x4027, [0xbe, 0x45, 0x6d, 0x9a, 0x0a, 0xd3, 0x9b, 0xb6]);
const MF_MT_DEFAULT_STRIDE: Guid = Guid::new(0x644b4e48, 0x1e02, 0x4516, [0xb0, 0xeb, 0xc0, 0x1c, 0xa9, 0xd4, 0x9a, 0xc6]);
const MF_MT_MPEG2_PROFILE: Guid = Guid::new(0xad76a80b, 0x2d5c, 0x4e0b, [0xb3, 0x75, 0x64, 0xe5, 0x20, 0x13, 0x70, 0x36]);
const MF_MT_AUDIO_NUM_CHANNELS: Guid = Guid::new(0x37e48bf5, 0x645e, 0x4c5b, [0x89, 0xde, 0xad, 0xa9, 0xe2, 0x9b, 0x69, 0x6a]);
const MF_MT_AUDIO_SAMPLES_PER_SECOND: Guid = Guid::new(0x5faeeae7, 0x0290, 0x4c31, [0x9e, 0x8a, 0xc5, 0x34, 0xf6, 0x8d, 0x9d, 0xba]);
const MF_MT_AUDIO_BITS_PER_SAMPLE: Guid = Guid::new(0xf2deb57f, 0x40fa, 0x4764, [0xaa, 0x33, 0xed, 0x4f, 0x2d, 0x1f, 0xf6, 0x69]);
const MF_MT_AUDIO_AVG_BYTES_PER_SECOND: Guid = Guid::new(0x1aab75c8, 0xcfef, 0x451c, [0xab, 0x95, 0xac, 0x03, 0x4b, 0x8e, 0x17, 0x31]);
const MF_MT_AUDIO_BLOCK_ALIGNMENT: Guid = Guid::new(0x322de230, 0x9eeb, 0x43bd, [0xab, 0x7a, 0xff, 0x41, 0x22, 0x51, 0x54, 0x1d]);
const MF_MT_AAC_PAYLOAD_TYPE: Guid = Guid::new(0xbfbabe79, 0x7434, 0x4d1c, [0x94, 0xf0, 0x72, 0xa3, 0xb9, 0xe1, 0x71, 0x88]);
const MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION: Guid = Guid::new(0x7632f0e6, 0x9538, 0x4d61, [0xac, 0xda, 0xea, 0x29, 0xc8, 0xc1, 0x44, 0x56]);

const MF_MEDIA_TYPE_VIDEO: Guid = Guid::mf_fourcc(0x73646976);
const MF_MEDIA_TYPE_AUDIO: Guid = Guid::mf_fourcc(0x73647561);
const MF_VIDEO_FORMAT_H264: Guid = Guid::mf_fourcc(0x34363248);
const MF_VIDEO_FORMAT_HEVC: Guid = Guid::mf_fourcc(0x43564548);
const MF_VIDEO_FORMAT_NV12: Guid = Guid::mf_fourcc(0x3231564E);
const MF_AUDIO_FORMAT_PCM: Guid = Guid::mf_fourcc(WAVE_FORMAT_PCM as u32);
const MF_AUDIO_FORMAT_AAC: Guid = Guid::mf_fourcc(0x00001610);

const MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS: Guid =
    Guid::new(0xa634a91c, 0x822b, 0x41b9, [0xa4, 0x94, 0x4d, 0xe4, 0x64, 0x36, 0x12, 0xb0]);
const MF_SINK_WRITER_DISABLE_THROTTLING: Guid =
    Guid::new(0x08b845d8, 0x2b74, 0x4afe, [0x9d, 0x53, 0xbe, 0x16, 0xd2, 0xd5, 0xae, 0x4f]);

type FnMfStartup = unsafe extern "system" fn(u32, u32) -> HResult;
type FnMfShutdown = unsafe extern "system" fn() -> HResult;
type FnMfCreateAttributes = unsafe extern "system" fn(*mut *mut c_void, u32) -> HResult;
type FnMfCreateMediaType = unsafe extern "system" fn(*mut *mut c_void) -> HResult;
type FnMfCreateSample = unsafe extern "system" fn(*mut *mut c_void) -> HResult;
type FnMfCreateMemoryBuffer = unsafe extern "system" fn(u32, *mut *mut c_void) -> HResult;
type FnMfCreateSinkWriterFromUrl =
    unsafe extern "system" fn(*const u16, *mut c_void, *mut c_void, *mut *mut c_void) -> HResult;

struct MfApi {
    startup: FnMfStartup,
    shutdown: FnMfShutdown,
    create_attributes: FnMfCreateAttributes,
    create_media_type: FnMfCreateMediaType,
    create_sample: FnMfCreateSample,
    create_memory_buffer: FnMfCreateMemoryBuffer,
    create_sink_writer_from_url: FnMfCreateSinkWriterFromUrl,
}

unsafe fn load_dll_sym<T: Copy>(dll: *mut c_void, sym: &str) -> Option<T> {
    let cs = CString::new(sym).ok()?;
    let p = GetProcAddress(dll, cs.as_ptr() as *const u8);
    if p.is_null() { None } else { Some(std::mem::transmute_copy(&p)) }
}

impl MfApi {
    fn load() -> Option<Self> {
        unsafe {
            let plat = LoadLibraryW(wide_null("mfplat.dll").as_ptr());
            let rw = LoadLibraryW(wide_null("mfreadwrite.dll").as_ptr());
            if plat.is_null() || rw.is_null() {
                return None;
            }
            Some(Self {
                startup: load_dll_sym(plat, "MFStartup")?,
                shutdown: load_dll_sym(plat, "MFShutdown")?,
                create_attributes: load_dll_sym(plat, "MFCreateAttributes")?,
                create_media_type: load_dll_sym(plat, "MFCreateMediaType")?,
                create_sample: load_dll_sym(plat, "MFCreateSample")?,
                create_memory_buffer: load_dll_sym(plat, "MFCreateMemoryBuffer")?,
                create_sink_writer_from_url: load_dll_sym(rw, "MFCreateSinkWriterFromURL")?,
            })
        }
    }
}

unsafe fn attr_set_u32(obj: *mut c_void, key: &Guid, val: u32) -> HResult {
    let f: unsafe extern "system" fn(*mut c_void, *const Guid, u32) -> HResult = vtbl_fn(obj, 21);
    f(obj, key, val)
}

unsafe fn attr_set_u64(obj: *mut c_void, key: &Guid, val: u64) -> HResult {
    let f: unsafe extern "system" fn(*mut c_void, *const Guid, u64) -> HResult = vtbl_fn(obj, 22);
    f(obj, key, val)
}

unsafe fn attr_set_guid(obj: *mut c_void, key: &Guid, val: &Guid) -> HResult {
    let f: unsafe extern "system" fn(*mut c_void, *const Guid, *const Guid) -> HResult = vtbl_fn(obj, 24);
    f(obj, key, val)
}

#[inline]
fn pack_u64(hi: u32, lo: u32) -> u64 {
    ((hi as u64) << 32) | (lo as u64)
}

/// Convert top-down BGRA8 (or RGBA8 when `rgb_swap`) into tight BT.601 studio-range NV12.
pub fn bgra_to_nv12(
    src: &[u8],
    width: u32,
    height: u32,
    pitch: u32,
    rgb_swap: bool,
    nv12_out: &mut [u8],
) {
    let w = (width & !1) as usize;
    let h = (height & !1) as usize;
    let y_size = w * h;
    let p = pitch as usize;
    if nv12_out.len() < y_size + y_size / 2 {
        return;
    }
    let (y_plane, uv_plane) = nv12_out.split_at_mut(y_size);

    for y in (0..h).step_by(2) {
        let row0 = y * p;
        let row1 = (y + 1) * p;
        if row1 + w * 4 > src.len() {
            break;
        }
        let s0 = &src[row0..row0 + w * 4];
        let s1 = &src[row1..row1 + w * 4];
        let (y0_dst, y1_dst) = y_plane[y * w..(y + 2) * w].split_at_mut(w);
        let uv_dst = &mut uv_plane[(y / 2) * w..(y / 2 + 1) * w];

        for x in (0..w).step_by(2) {
            let mut r_sum: i32 = 0;
            let mut g_sum: i32 = 0;
            let mut b_sum: i32 = 0;

            let px_indices = [(s0, x, 0), (s0, x + 1, 1), (s1, x, 2), (s1, x + 1, 3)];
            for &(row, px, slot) in &px_indices {
                let off = px * 4;
                let (b, g, r) = if rgb_swap {
                    (row[off + 2] as i32, row[off + 1] as i32, row[off] as i32)
                } else {
                    (row[off] as i32, row[off + 1] as i32, row[off + 2] as i32)
                };
                let yv = (((66 * r + 129 * g + 25 * b + 128) >> 8) + 16).clamp(16, 235) as u8;
                match slot {
                    0 => y0_dst[x] = yv,
                    1 => y0_dst[x + 1] = yv,
                    2 => y1_dst[x] = yv,
                    _ => y1_dst[x + 1] = yv,
                }
                r_sum += r;
                g_sum += g;
                b_sum += b;
            }
            let ra = r_sum >> 2;
            let ga = g_sum >> 2;
            let ba = b_sum >> 2;
            let u = (((-38 * ra - 74 * ga + 112 * ba + 128) >> 8) + 128).clamp(16, 240) as u8;
            let v = (((112 * ra - 94 * ga - 18 * ba + 128) >> 8) + 128).clamp(16, 240) as u8;
            uv_dst[x] = u;
            uv_dst[x + 1] = v;
        }
    }
}

pub struct MfMp4Writer {
    _com: ComGuard,
    mf: MfApi,
    writer: *mut c_void,
    video_stream: u32,
    audio_stream: Option<u32>,
    width: u32,
    height: u32,
    default_dur_100ns: i64,
    first_qpc: Option<u64>,
    qpc_freq: u64,
    last_video_pts_100ns: i64,
    audio_samples_written: u64,
    nv12_scratch: Vec<u8>,
    pub active_codec_label: String,
    pub has_audio: bool,
    finalized: bool,
}

impl MfMp4Writer {
    pub fn create(
        path: &Path,
        width: u32,
        height: u32,
        fps: u32,
        bitrate_mbps: u32,
        codec: VideoCodec,
        want_audio: bool,
    ) -> Result<Self, String> {
        let w = (width & !1).max(2);
        let h = (height & !1).max(2);
        let fps = fps.clamp(15, 60);
        let com = ComGuard::init_mta();
        let mf = MfApi::load().ok_or_else(|| "mfplat.dll/mfreadwrite.dll unavailable".to_string())?;

        unsafe {
            let hr = (mf.startup)(MF_VERSION, 0);
            if !succeeded(hr) {
                return Err(format!("MFStartup failed hr=0x{:08X}", hr as u32));
            }

            let mut attrs: *mut c_void = ptr::null_mut();
            let hr = (mf.create_attributes)(&mut attrs, 4);
            if !succeeded(hr) {
                let _ = (mf.shutdown)();
                return Err(format!("MFCreateAttributes failed hr=0x{:08X}", hr as u32));
            }
            let _ = attr_set_u32(attrs, &MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, 1);
            let _ = attr_set_u32(attrs, &MF_SINK_WRITER_DISABLE_THROTTLING, 1);

            let mut writer: *mut c_void = ptr::null_mut();
            let wpath = wide_null(&path.to_string_lossy());
            let hr = (mf.create_sink_writer_from_url)(wpath.as_ptr(), ptr::null_mut(), attrs, &mut writer);
            com_release(attrs);
            if !succeeded(hr) || writer.is_null() {
                let _ = (mf.shutdown)();
                return Err(format!("MFCreateSinkWriterFromURL failed hr=0x{:08X}", hr as u32));
            }

            let add_stream: unsafe extern "system" fn(*mut c_void, *mut c_void, *mut u32) -> HResult =
                vtbl_fn(writer, 3);
            let set_input: unsafe extern "system" fn(*mut c_void, u32, *mut c_void, *mut c_void) -> HResult =
                vtbl_fn(writer, 4);
            let begin_writing: unsafe extern "system" fn(*mut c_void) -> HResult =
                vtbl_fn(writer, 5);

            // Try requested codec (HEVC if selected), fall back cleanly to inbox H.264 AVC
            let try_codecs: &[(&Guid, &str)] = match codec {
                VideoCodec::H265 => &[(&MF_VIDEO_FORMAT_HEVC, "MF HEVC"), (&MF_VIDEO_FORMAT_H264, "MF H.264")],
                _ => &[(&MF_VIDEO_FORMAT_H264, "MF H.264")],
            };

            let mut video_stream: u32 = 0;
            let mut active_label = String::new();
            let mut video_ok = false;

            for &(subtype, label) in try_codecs {
                let mut out_mt: *mut c_void = ptr::null_mut();
                if !succeeded((mf.create_media_type)(&mut out_mt)) {
                    continue;
                }
                let _ = attr_set_guid(out_mt, &MF_MT_MAJOR_TYPE, &MF_MEDIA_TYPE_VIDEO);
                let _ = attr_set_guid(out_mt, &MF_MT_SUBTYPE, subtype);
                let _ = attr_set_u32(out_mt, &MF_MT_AVG_BITRATE, bitrate_mbps.clamp(2, 50) * 1_000_000);
                let _ = attr_set_u32(out_mt, &MF_MT_INTERLACE_MODE, MF_VIDEO_INTERLACE_PROGRESSIVE);
                let _ = attr_set_u64(out_mt, &MF_MT_FRAME_SIZE, pack_u64(w, h));
                let _ = attr_set_u64(out_mt, &MF_MT_FRAME_RATE, pack_u64(fps, 1));
                let _ = attr_set_u64(out_mt, &MF_MT_PIXEL_ASPECT_RATIO, pack_u64(1, 1));
                if *subtype == MF_VIDEO_FORMAT_H264 {
                    let _ = attr_set_u32(out_mt, &MF_MT_MPEG2_PROFILE, EAVENC_H264_PROFILE_MAIN);
                }

                let mut stream_idx: u32 = 0;
                let hr_add = add_stream(writer, out_mt, &mut stream_idx);
                com_release(out_mt);
                if !succeeded(hr_add) {
                    continue;
                }

                let mut in_mt: *mut c_void = ptr::null_mut();
                if !succeeded((mf.create_media_type)(&mut in_mt)) {
                    continue;
                }
                let _ = attr_set_guid(in_mt, &MF_MT_MAJOR_TYPE, &MF_MEDIA_TYPE_VIDEO);
                let _ = attr_set_guid(in_mt, &MF_MT_SUBTYPE, &MF_VIDEO_FORMAT_NV12);
                let _ = attr_set_u32(in_mt, &MF_MT_INTERLACE_MODE, MF_VIDEO_INTERLACE_PROGRESSIVE);
                let _ = attr_set_u64(in_mt, &MF_MT_FRAME_SIZE, pack_u64(w, h));
                let _ = attr_set_u64(in_mt, &MF_MT_FRAME_RATE, pack_u64(fps, 1));
                let _ = attr_set_u64(in_mt, &MF_MT_PIXEL_ASPECT_RATIO, pack_u64(1, 1));
                let _ = attr_set_u32(in_mt, &MF_MT_DEFAULT_STRIDE, w);

                let hr_in = set_input(writer, stream_idx, in_mt, ptr::null_mut());
                com_release(in_mt);
                if succeeded(hr_in) {
                    video_stream = stream_idx;
                    active_label = label.to_string();
                    video_ok = true;
                    break;
                }
            }

            if !video_ok {
                com_release(writer);
                let _ = (mf.shutdown)();
                return Err("Failed to configure Media Foundation H.264/HEVC video stream".to_string());
            }

            // Optional AAC audio stream (48 kHz, 16-bit, stereo PCM -> 192 kbps AAC)
            let mut audio_stream: Option<u32> = None;
            if want_audio {
                let mut a_out: *mut c_void = ptr::null_mut();
                if succeeded((mf.create_media_type)(&mut a_out)) {
                    let _ = attr_set_guid(a_out, &MF_MT_MAJOR_TYPE, &MF_MEDIA_TYPE_AUDIO);
                    let _ = attr_set_guid(a_out, &MF_MT_SUBTYPE, &MF_AUDIO_FORMAT_AAC);
                    let _ = attr_set_u32(a_out, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                    let _ = attr_set_u32(a_out, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
                    let _ = attr_set_u32(a_out, &MF_MT_AUDIO_NUM_CHANNELS, 2);
                    let _ = attr_set_u32(a_out, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 24000); // 192 kbps
                    let _ = attr_set_u32(a_out, &MF_MT_AAC_PAYLOAD_TYPE, 0); // raw AAC
                    let _ = attr_set_u32(a_out, &MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x29);

                    let mut a_idx: u32 = 0;
                    let hr_a = add_stream(writer, a_out, &mut a_idx);
                    com_release(a_out);

                    if succeeded(hr_a) {
                        let mut a_in: *mut c_void = ptr::null_mut();
                        if succeeded((mf.create_media_type)(&mut a_in)) {
                            let _ = attr_set_guid(a_in, &MF_MT_MAJOR_TYPE, &MF_MEDIA_TYPE_AUDIO);
                            let _ = attr_set_guid(a_in, &MF_MT_SUBTYPE, &MF_AUDIO_FORMAT_PCM);
                            let _ = attr_set_u32(a_in, &MF_MT_AUDIO_NUM_CHANNELS, 2);
                            let _ = attr_set_u32(a_in, &MF_MT_AUDIO_SAMPLES_PER_SECOND, 48000);
                            let _ = attr_set_u32(a_in, &MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
                            let _ = attr_set_u32(a_in, &MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
                            let _ = attr_set_u32(a_in, &MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 48000 * 4);
                            if succeeded(set_input(writer, a_idx, a_in, ptr::null_mut())) {
                                audio_stream = Some(a_idx);
                            }
                            com_release(a_in);
                        }
                    }
                }
            }

            let hr = begin_writing(writer);
            if !succeeded(hr) {
                com_release(writer);
                let _ = (mf.shutdown)();
                return Err(format!("IMFSinkWriter::BeginWriting failed hr=0x{:08X}", hr as u32));
            }

            let nv12_len = (w as usize) * (h as usize) * 3 / 2;
            Ok(Self {
                _com: com,
                mf,
                writer,
                video_stream,
                audio_stream,
                width: w,
                height: h,
                default_dur_100ns: (10_000_000i64 / fps as i64).max(166_667),
                first_qpc: None,
                qpc_freq: qpc_frequency(),
                last_video_pts_100ns: -1,
                audio_samples_written: 0,
                nv12_scratch: vec![0u8; nv12_len],
                active_codec_label: active_label,
                has_audio: audio_stream.is_some(),
                finalized: false,
            })
        }
    }

    pub fn write_bgra_frame(
        &mut self,
        src: &[u8],
        pitch: u32,
        rgb_swap: bool,
        qpc_ts: u64,
    ) -> Result<(), String> {
        let ts = if qpc_ts != 0 { qpc_ts } else { qpc_now() };
        let base = *self.first_qpc.get_or_insert(ts);
        let delta_qpc = ts.saturating_sub(base);
        let mut pts_100ns = ((delta_qpc as u128 * 10_000_000u128) / (self.qpc_freq as u128)) as i64;
        if pts_100ns <= self.last_video_pts_100ns {
            pts_100ns = self.last_video_pts_100ns + 10_000; // monotonic >= +1 ms
        }
        self.last_video_pts_100ns = pts_100ns;

        bgra_to_nv12(src, self.width, self.height, pitch, rgb_swap, &mut self.nv12_scratch);
        self.write_raw_sample(self.video_stream, &self.nv12_scratch, pts_100ns, self.default_dur_100ns)
    }

    pub fn write_audio_pcm_i16(&mut self, samples_interleaved: &[i16]) -> Result<(), String> {
        let Some(stream_idx) = self.audio_stream else {
            return Ok(());
        };
        let frames = samples_interleaved.len() / 2;
        if frames == 0 {
            return Ok(());
        }
        let bytes = unsafe {
            std::slice::from_raw_parts(samples_interleaved.as_ptr() as *const u8, frames * 4)
        };
        let pts_100ns = ((self.audio_samples_written as u128 * 10_000_000u128) / 48000u128) as i64;
        let dur_100ns = ((frames as u128 * 10_000_000u128) / 48000u128) as i64;
        self.audio_samples_written += frames as u64;
        self.write_raw_sample(stream_idx, bytes, pts_100ns, dur_100ns.max(1))
    }

    fn write_raw_sample(&self, stream_idx: u32, payload: &[u8], pts_100ns: i64, dur_100ns: i64) -> Result<(), String> {
        unsafe {
            let mut buf: *mut c_void = ptr::null_mut();
            let hr = (self.mf.create_memory_buffer)(payload.len() as u32, &mut buf);
            if !succeeded(hr) || buf.is_null() {
                return Err(format!("MFCreateMemoryBuffer failed hr=0x{:08X}", hr as u32));
            }

            let lock_fn: unsafe extern "system" fn(*mut c_void, *mut *mut u8, *mut u32, *mut u32) -> HResult =
                vtbl_fn(buf, 3);
            let unlock_fn: unsafe extern "system" fn(*mut c_void) -> HResult = vtbl_fn(buf, 4);
            let set_len_fn: unsafe extern "system" fn(*mut c_void, u32) -> HResult = vtbl_fn(buf, 6);

            let mut dst_ptr: *mut u8 = ptr::null_mut();
            let hr = lock_fn(buf, &mut dst_ptr, ptr::null_mut(), ptr::null_mut());
            if !succeeded(hr) || dst_ptr.is_null() {
                com_release(buf);
                return Err(format!("IMFMediaBuffer::Lock failed hr=0x{:08X}", hr as u32));
            }
            ptr::copy_nonoverlapping(payload.as_ptr(), dst_ptr, payload.len());
            let _ = unlock_fn(buf);
            let _ = set_len_fn(buf, payload.len() as u32);

            let mut sample: *mut c_void = ptr::null_mut();
            let hr = (self.mf.create_sample)(&mut sample);
            if !succeeded(hr) || sample.is_null() {
                com_release(buf);
                return Err(format!("MFCreateSample failed hr=0x{:08X}", hr as u32));
            }

            // IMFSample::AddBuffer [42], SetSampleTime [36], SetSampleDuration [38]
            let add_buf: unsafe extern "system" fn(*mut c_void, *mut c_void) -> HResult = vtbl_fn(sample, 42);
            let set_time: unsafe extern "system" fn(*mut c_void, i64) -> HResult = vtbl_fn(sample, 36);
            let set_dur: unsafe extern "system" fn(*mut c_void, i64) -> HResult = vtbl_fn(sample, 38);
            let write_sample: unsafe extern "system" fn(*mut c_void, u32, *mut c_void) -> HResult =
                vtbl_fn(self.writer, 6);

            let _ = add_buf(sample, buf);
            let _ = set_time(sample, pts_100ns);
            let _ = set_dur(sample, dur_100ns);
            let hr = write_sample(self.writer, stream_idx, sample);

            com_release(sample);
            com_release(buf);
            if !succeeded(hr) {
                return Err(format!("IMFSinkWriter::WriteSample(stream={}) failed hr=0x{:08X}", stream_idx, hr as u32));
            }
            Ok(())
        }
    }

    pub fn finish(&mut self) -> Result<(), String> {
        if self.finalized {
            return Ok(());
        }
        self.finalized = true;
        unsafe {
            let finalize: unsafe extern "system" fn(*mut c_void) -> HResult = vtbl_fn(self.writer, 11);
            let hr = finalize(self.writer);
            if !succeeded(hr) {
                return Err(format!("IMFSinkWriter::Finalize failed hr=0x{:08X}", hr as u32));
            }
        }
        Ok(())
    }
}

impl Drop for MfMp4Writer {
    fn drop(&mut self) {
        let _ = self.finish();
        unsafe {
            com_release(self.writer);
            self.writer = ptr::null_mut();
            let _ = (self.mf.shutdown)();
        }
    }
}
