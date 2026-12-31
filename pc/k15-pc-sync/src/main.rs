#![windows_subsystem = "windows"]

use std::f32::consts::PI;
use std::io::{BufRead, BufReader, Cursor, Read, Write};
use std::net::{TcpStream, UdpSocket};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

const WAKE_SESSION: u32 = 1 << 0;
const WAKE_MEDIA: u32 = 1 << 1;
const WAKE_PLAYBACK: u32 = 1 << 2;
const WAKE_TIMELINE: u32 = 1 << 3;
const WAKE_SEEK: u32 = 1 << 4;

struct ComGuard {
    inited: bool,
}

impl ComGuard {
    fn new() -> Self {
        let hr = unsafe { CoInitializeEx(None, COINIT_MULTITHREADED) };
        Self { inited: hr.is_ok() }
    }
}

impl Drop for ComGuard {
    fn drop(&mut self) {
        if self.inited {
            unsafe { CoUninitialize() };
        }
    }
}

struct RunningGuard(Arc<AtomicBool>);
impl Drop for RunningGuard {
    fn drop(&mut self) {
        self.0.store(false, Ordering::SeqCst);
    }
}

use image::codecs::jpeg::JpegEncoder;
use image::imageops::FilterType;
use windows::Foundation::{EventRegistrationToken, TypedEventHandler};
use windows::Media::Control::{
    GlobalSystemMediaTransportControlsSession as SmtcSession,
    GlobalSystemMediaTransportControlsSessionManager as SmtcManager,
    GlobalSystemMediaTransportControlsSessionPlaybackStatus as PlaybackStatus,
};
use windows::Storage::Streams::{DataReader, IRandomAccessStreamReference};
use windows::Win32::Devices::FunctionDiscovery::PKEY_Device_FriendlyName;
use windows::Win32::Media::Audio::{
    eConsole, eRender, IAudioCaptureClient, IAudioClient, IMMDevice, IMMDeviceEnumerator,
    MMDeviceEnumerator, AUDCLNT_BUFFERFLAGS_SILENT, AUDCLNT_SHAREMODE_SHARED,
    AUDCLNT_STREAMFLAGS_LOOPBACK, DEVICE_STATE_ACTIVE, WAVEFORMATEX,
};
use windows::Win32::System::Com::{
    CoCreateInstance, CoInitializeEx, CoTaskMemFree, CoUninitialize, CLSCTX_ALL,
    COINIT_MULTITHREADED, STGM_READ,
};

const NBANDS: usize = 64;
const FFT_MAGIC: u32 = 0x4B313553; // "K15S"

// KSDATAFORMAT_SUBTYPE_IEEE_FLOAT: 00000003-0000-0010-8000-00aa00389b71
const GUID_IEEE_FLOAT: [u8; 16] = [
    0x03, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71,
];
// KSDATAFORMAT_SUBTYPE_PCM: 00000001-0000-0010-8000-00aa00389b71
const GUID_PCM: [u8; 16] = [
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71,
];

#[derive(Copy, Clone, PartialEq)]
enum SampleFmt {
    Float32,
    Int32,
    Int16,
    Unsupported,
}

// ---------- Fast On-Demand Windows WASAPI Loopback -> 50 fps Stereo FFT ----------

// Adaptive FFT size keeps ~43-47 Hz bin spacing even at 96/192/384 kHz hi-res USB DAC rates
fn choose_nfft(sample_rate_hz: f64) -> usize {
    if sample_rate_hz <= 56_000.0 {
        1024
    } else if sample_rate_hz <= 112_000.0 {
        2048
    } else if sample_rate_hz <= 224_000.0 {
        4096
    } else {
        8192
    }
}

struct WasapiFft {
    running: Arc<AtomicBool>,
    handle: Mutex<Option<thread::JoinHandle<()>>>,
    device_pref: String,
    mix_label: Arc<Mutex<String>>,
}

impl WasapiFft {
    fn new(device_pref: String, mix_label: Arc<Mutex<String>>) -> Self {
        Self {
            running: Arc::new(AtomicBool::new(false)),
            handle: Mutex::new(None),
            device_pref,
            mix_label,
        }
    }

    fn start(&self, host: String, port: u16) {
        if self.running.swap(true, Ordering::SeqCst) {
            return;
        }
        let running = self.running.clone();
        let pref = self.device_pref.clone();
        let mix_label = self.mix_label.clone();
        let h = thread::spawn(move || fft_worker(running, host, port, pref, mix_label));
        *self.handle.lock().unwrap() = Some(h);
    }

    fn stop(&self) {
        self.running.store(false, Ordering::SeqCst);
        if let Some(h) = self.handle.lock().unwrap().take() {
            let _ = h.join();
        }
    }
}

fn fft_radix2(re: &mut [f32], im: &mut [f32]) {
    let n = re.len();
    let mut j = 0usize;
    for i in 1..n {
        let mut bit = n >> 1;
        while (j & bit) != 0 {
            j ^= bit;
            bit >>= 1;
        }
        j ^= bit;
        if i < j {
            re.swap(i, j);
            im.swap(i, j);
        }
    }
    let mut len = 2usize;
    while len <= n {
        let ang = -2.0 * std::f64::consts::PI / (len as f64);
        let wlr = ang.cos() as f32;
        let wli = ang.sin() as f32;
        let half = len >> 1;
        let mut i = 0;
        while i < n {
            let (mut wr, mut wi) = (1.0f32, 0.0f32);
            for k in 0..half {
                let u = i + k;
                let v = u + half;
                let tr = re[v] * wr - im[v] * wi;
                let ti = re[v] * wi + im[v] * wr;
                re[v] = re[u] - tr;
                im[v] = im[u] - ti;
                re[u] += tr;
                im[u] += ti;
                let nwr = wr * wlr - wi * wli;
                wi = wr * wli + wi * wlr;
                wr = nwr;
            }
            i += len;
        }
        len <<= 1;
    }
}

fn matches_device(name: &str, pref: &str) -> bool {
    let name = name.to_ascii_lowercase();
    match pref {
        "" | "auto" | "default" => false,
        "k15" => name.split(|c: char| !c.is_ascii_alphanumeric()).any(|s| s == "k15"),
        _ => name.contains(pref),
    }
}

unsafe fn pick_wasapi_device(enumerator: &IMMDeviceEnumerator, pref: &str) -> Option<(IMMDevice, bool)> {
    let pref = pref.trim().to_ascii_lowercase();
    if !matches!(pref.as_str(), "" | "auto" | "default") {
        if let Ok(coll) = enumerator.EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE) {
            for idx in 0..coll.GetCount().unwrap_or(0) {
                let Ok(dev) = coll.Item(idx) else { continue };
                let Ok(store) = dev.OpenPropertyStore(STGM_READ) else { continue };
                let Ok(prop) = store.GetValue(&PKEY_Device_FriendlyName) else { continue };
                if matches_device(&prop.to_string(), &pref) {
                    return Some((dev, true));
                }
            }
        }
    }
    enumerator.GetDefaultAudioEndpoint(eRender, eConsole).ok().map(|dev| (dev, false))
}

unsafe fn endpoint_id(dev: &IMMDevice) -> Option<String> {
    let ptr = dev.GetId().ok()?;
    let value = ptr.to_string().ok();
    CoTaskMemFree(Some(ptr.0.cast()));
    value
}

fn format_mix(rate: u32) -> String {
    if rate % 1000 == 0 {
        format!("Windows Mix {}K", rate / 1000)
    } else {
        format!("Windows Mix {:.1}K", rate as f64 / 1000.0)
    }
}

// Query the shared mix format without opening a capture stream.
unsafe fn idle_mix_label(pref: &str) -> Option<String> {
    let e: IMMDeviceEnumerator = CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL).ok()?;
    let (dev, _) = pick_wasapi_device(&e, pref)?;
    let client: IAudioClient = dev.Activate(CLSCTX_ALL, None).ok()?;
    let p = client.GetMixFormat().ok()?;
    if p.is_null() { return None; }
    let rate = (*p).nSamplesPerSec;
    CoTaskMemFree(Some(p.cast()));
    Some(format_mix(rate))
}

fn fft_worker(
    running: Arc<AtomicBool>,
    host: String,
    port: u16,
    device_pref: String,
    mix_label: Arc<Mutex<String>>,
) {
    let _running_guard = RunningGuard(running.clone());
    let _com = ComGuard::new();

    let mut pkt = [0u8; 4 + NBANDS * 8];
    pkt[0..4].copy_from_slice(&FFT_MAGIC.to_le_bytes());

    if !_com.inited { return; }
    let udp = loop {
        if !running.load(Ordering::Relaxed) { return; }
        match UdpSocket::bind("0.0.0.0:0") {
            Ok(u) => break u,
            Err(_) => thread::sleep(Duration::from_millis(350)),
        }
    };
    let dest = format!("{}:{}", host, port);

    while running.load(Ordering::Relaxed) {
        let ok = unsafe {
            run_wasapi_session(&running, &udp, &dest, &device_pref, &mix_label, &mut pkt)
        };
        if !ok && running.load(Ordering::Relaxed) {
            mix_label.lock().unwrap().clear();
            thread::sleep(Duration::from_millis(350));
        }
    }
}

unsafe fn run_wasapi_session(
    running: &Arc<AtomicBool>,
    udp: &UdpSocket,
    dest: &str,
    device_pref: &str,
    mix_label: &Arc<Mutex<String>>,
    pkt: &mut [u8; 4 + NBANDS * 8],
) -> bool {
    let enumerator: IMMDeviceEnumerator =
        match CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL) {
            Ok(e) => e,
            Err(_) => return false,
        };
    let (device, preferred) = match pick_wasapi_device(&enumerator, device_pref) {
        Some(d) => d,
        None => return false,
    };
    let client: IAudioClient = match device.Activate(CLSCTX_ALL, None) {
        Ok(c) => c,
        Err(_) => return false,
    };
    let fmt_ptr = match client.GetMixFormat() {
        Ok(p) if !p.is_null() => p,
        _ => return false,
    };
    let fmt: WAVEFORMATEX = *fmt_ptr;
    let ch = (fmt.nChannels as usize).max(1);
    let bps = fmt.wBitsPerSample as usize;
    let block_align = (fmt.nBlockAlign as usize).max(1);
    let sr = (fmt.nSamplesPerSec as f64).max(8000.0);

    // Inspect WAVEFORMATEXTENSIBLE.SubFormat accurately instead of assuming float for all 32-bit streams
    let sample_fmt = if fmt.wFormatTag == 3 && bps == 32 {
        SampleFmt::Float32
    } else if fmt.wFormatTag == 1 && bps == 16 {
        SampleFmt::Int16
    } else if fmt.wFormatTag == 1 && bps == 32 {
        SampleFmt::Int32
    } else if fmt.wFormatTag == 0xFFFE && fmt.cbSize >= 22 {
        let ext_bytes = std::slice::from_raw_parts(
            (fmt_ptr as *const u8).add(std::mem::size_of::<WAVEFORMATEX>()),
            22,
        );
        let subfmt = &ext_bytes[6..22];
        if subfmt == GUID_IEEE_FLOAT && bps == 32 {
            SampleFmt::Float32
        } else if subfmt == GUID_PCM && bps == 32 {
            SampleFmt::Int32
        } else if subfmt == GUID_PCM && bps == 16 {
            SampleFmt::Int16
        } else {
            SampleFmt::Unsupported
        }
    } else {
        SampleFmt::Unsupported
    };

    let init_res = client.Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        1_000_000, // 100 ms buffer
        0,
        fmt_ptr,
        None,
    );
    CoTaskMemFree(Some(fmt_ptr as *const _));
    if init_res.is_err() || sample_fmt == SampleFmt::Unsupported {
        return false;
    }

    let capture: IAudioCaptureClient = match client.GetService() {
        Ok(c) => c,
        Err(_) => return false,
    };
    if client.Start().is_err() {
        return false;
    }

    *mix_label.lock().unwrap() = format_mix(fmt.nSamplesPerSec);
    let current_id = endpoint_id(&device);
    let mut last_device_check = Instant::now();
    let nfft = choose_nfft(sr);
    let mask = nfft - 1;
    let mut hann = vec![0.0f32; nfft];
    for (i, h) in hann.iter_mut().enumerate() {
        *h = 0.5 * (1.0 - (2.0 * PI * (i as f32) / ((nfft - 1) as f32)).cos());
    }
    let mut ring_l = vec![0.0f32; nfft];
    let mut ring_r = vec![0.0f32; nfft];
    let mut re = vec![0.0f32; nfft];
    let mut im = vec![0.0f32; nfft];

    // Precompute 64 log-spaced band bin edges (28 Hz .. 18 kHz) matching k15-vumeter.c exactly
    let mut band_lo_bin = [1.0f32; NBANDS];
    let mut band_hi_bin = [1.0f32; NBANDS];
    let mut tilt = [0.0f32; NBANDS];
    let f_min = 28.0f64;
    let f_max = 18000.0f64.min(sr * 0.48);
    let bin_hz = sr / (nfft as f64);
    for b in 0..NBANDS {
        let f_lo = f_min * (f_max / f_min).powf(b as f64 / NBANDS as f64);
        let f_hi = f_min * (f_max / f_min).powf((b + 1) as f64 / NBANDS as f64);
        let f_mid = (f_lo * f_hi).sqrt();
        band_lo_bin[b] = (f_lo / bin_hz) as f32;
        band_hi_bin[b] = (f_hi / bin_hz) as f32;
        let oct = if f_mid > 180.0 {
            (f_mid / 180.0).log2() as f32
        } else {
            0.0
        };
        tilt[b] = 8.0 + oct * 2.8;
    }

    let mut mag2_l = vec![0.0f32; nfft / 2 + 1];
    let mut mag2_r = vec![0.0f32; nfft / 2 + 1];
    let inv_norm = 4.0f32 / (nfft as f32);
    let inv_norm2 = inv_norm * inv_norm;

    let mut wr = 0usize;
    let mut last_send = Instant::now();
    let mut last_audio_at = Instant::now() - Duration::from_secs(1);
    let mut sent_silence = false;

    while running.load(Ordering::Relaxed) {
        if !preferred && last_device_check.elapsed() >= Duration::from_secs(4) {
            last_device_check = Instant::now();
            if let Some((desired, _)) = pick_wasapi_device(&enumerator, device_pref) {
                if let Some(id) = endpoint_id(&desired) {
                    if current_id.as_ref().is_some_and(|old| old != &id) {
                        let _ = client.Stop();
                        return true;
                    }
                }
            }
        }
        let mut next_pkt = match capture.GetNextPacketSize() {
            Ok(n) => n,
            Err(_) => {
                let _ = client.Stop();
                return false;
            }
        };
        while next_pkt > 0 && running.load(Ordering::Relaxed) {
            let mut data_ptr = std::ptr::null_mut();
            let mut frames = 0u32;
            let mut flags = 0u32;
            if capture
                .GetBuffer(&mut data_ptr, &mut frames, &mut flags, None, None)
                .is_err()
            {
                let _ = client.Stop();
                return false;
            }
            if (flags & (AUDCLNT_BUFFERFLAGS_SILENT.0 as u32)) != 0 || data_ptr.is_null() {
                for _ in 0..frames {
                    ring_l[wr] = 0.0;
                    ring_r[wr] = 0.0;
                    wr = (wr + 1) & mask;
                }
            } else {
                last_audio_at = Instant::now();
                sent_silence = false;
                let bytes = (frames as usize) * block_align;
                let slice = std::slice::from_raw_parts(data_ptr, bytes);
                for f in 0..(frames as usize) {
                    let off = f * block_align;
                    let (sl, sr_s) = match sample_fmt {
                        SampleFmt::Float32 if off + 4 <= bytes => {
                            let l = f32::from_le_bytes(slice[off..off + 4].try_into().unwrap());
                            let r = if ch > 1 && off + 8 <= bytes {
                                f32::from_le_bytes(slice[off + 4..off + 8].try_into().unwrap())
                            } else {
                                l
                            };
                            (l, r)
                        }
                        SampleFmt::Int32 if off + 4 <= bytes => {
                            let l = i32::from_le_bytes(slice[off..off + 4].try_into().unwrap())
                                as f32
                                / 2147483648.0;
                            let r = if ch > 1 && off + 8 <= bytes {
                                i32::from_le_bytes(slice[off + 4..off + 8].try_into().unwrap())
                                    as f32
                                    / 2147483648.0
                            } else {
                                l
                            };
                            (l, r)
                        }
                        SampleFmt::Int16 if off + 2 <= bytes => {
                            let l = i16::from_le_bytes(slice[off..off + 2].try_into().unwrap())
                                as f32
                                / 32768.0;
                            let r = if ch > 1 && off + 4 <= bytes {
                                i16::from_le_bytes(slice[off + 2..off + 4].try_into().unwrap())
                                    as f32
                                    / 32768.0
                            } else {
                                l
                            };
                            (l, r)
                        }
                        _ => (0.0, 0.0),
                    };
                    ring_l[wr] = sl;
                    ring_r[wr] = sr_s;
                    wr = (wr + 1) & mask;
                }
            }
            if capture.ReleaseBuffer(frames).is_err() {
                let _ = client.Stop();
                return false;
            }
            next_pkt = match capture.GetNextPacketSize() {
                Ok(n) => n,
                Err(_) => {
                    let _ = client.Stop();
                    return false;
                }
            };
        }

        if last_send.elapsed() >= Duration::from_millis(20) {
            last_send = Instant::now();
            if last_audio_at.elapsed() >= Duration::from_millis(150) {
                if !sent_silence {
                    ring_l.fill(0.0);
                    ring_r.fill(0.0);
                    let floor_bytes = (-72.0f32).to_le_bytes();
                    for b in 0..NBANDS {
                        let off_l = 4 + b * 4;
                        let off_r = 4 + (NBANDS + b) * 4;
                        pkt[off_l..off_l + 4].copy_from_slice(&floor_bytes);
                        pkt[off_r..off_r + 4].copy_from_slice(&floor_bytes);
                    }
                    let _ = udp.send_to(pkt, dest);
                    sent_silence = true;
                }
                thread::sleep(Duration::from_millis(25));
                continue;
            }
            for i in 0..nfft {
                let idx = (wr + i) & mask;
                re[i] = ring_l[idx] * hann[i];
                im[i] = ring_r[idx] * hann[i];
            }
            fft_radix2(&mut re, &mut im);

            mag2_l[0] = (re[0] * re[0]) * inv_norm2;
            mag2_r[0] = (im[0] * im[0]) * inv_norm2;
            for k in 1..(nfft / 2) {
                let nk = nfft - k;
                let lr = 0.5 * (re[k] + re[nk]);
                let li = 0.5 * (im[k] - im[nk]);
                let rr = 0.5 * (im[k] + im[nk]);
                let ri = 0.5 * (re[nk] - re[k]);
                mag2_l[k] = (lr * lr + li * li) * inv_norm2;
                mag2_r[k] = (rr * rr + ri * ri) * inv_norm2;
            }
            mag2_l[nfft / 2] = (re[nfft / 2] * re[nfft / 2]) * inv_norm2;
            mag2_r[nfft / 2] = (im[nfft / 2] * im[nfft / 2]) * inv_norm2;

            for b in 0..NBANDS {
                let lo = band_lo_bin[b];
                let hi = band_hi_bin[b];
                let k0 = (lo.floor() as usize).max(1);
                let k1 = (hi.ceil() as usize).min(nfft / 2).max(k0);

                let (pwr_l, pwr_r) = if hi - lo < 1.0 {
                    let mid = 0.5 * (lo + hi);
                    let mut km = mid.floor() as isize;
                    let mut frac = mid - (km as f32);
                    if km < 1 {
                        km = 1;
                        frac = 0.0;
                    }
                    if km >= (nfft / 2) as isize {
                        km = (nfft / 2 - 1) as isize;
                        frac = 1.0;
                    }
                    let ku = km as usize;
                    (
                        mag2_l[ku] * (1.0 - frac) + mag2_l[ku + 1] * frac,
                        mag2_r[ku] * (1.0 - frac) + mag2_r[ku + 1] * frac,
                    )
                } else {
                    let (mut sl, mut ml, mut sr_sum, mut mr) = (0.0f32, 0.0f32, 0.0f32, 0.0f32);
                    let cnt = (k1 - k0 + 1) as f32;
                    for k in k0..=k1 {
                        sl += mag2_l[k];
                        if mag2_l[k] > ml {
                            ml = mag2_l[k];
                        }
                        sr_sum += mag2_r[k];
                        if mag2_r[k] > mr {
                            mr = mag2_r[k];
                        }
                    }
                    (
                        (sl / cnt) * 0.45 + ml * 0.55,
                        (sr_sum / cnt) * 0.45 + mr * 0.55,
                    )
                };

                let db_l = if pwr_l > 1e-8 {
                    (10.0 * pwr_l.log10() + tilt[b]).clamp(-72.0, 0.0)
                } else {
                    -72.0
                };
                let db_r = if pwr_r > 1e-8 {
                    (10.0 * pwr_r.log10() + tilt[b]).clamp(-72.0, 0.0)
                } else {
                    -72.0
                };
                let off_l = 4 + b * 4;
                let off_r = 4 + (NBANDS + b) * 4;
                pkt[off_l..off_l + 4].copy_from_slice(&db_l.to_le_bytes());
                pkt[off_r..off_r + 4].copy_from_slice(&db_r.to_le_bytes());
            }
            let _ = udp.send_to(pkt, dest);
        }

        thread::sleep(Duration::from_millis(5));
    }

    let _ = client.Stop();
    true
}

// ---------- SMTC Helpers ----------

fn clean_field(s: &str) -> String {
    s.chars()
        .map(|c| match c {
            '\r' | '\n' | '|' => ' ',
            _ => c,
        })
        .collect::<String>()
        .trim()
        .to_string()
}

fn friendly_source_name(app_id: &str) -> String {
    let lc = app_id.to_ascii_lowercase();
    if lc.contains("spotify") {
        "Spotify".into()
    } else if lc.contains("tidal") {
        "TIDAL".into()
    } else if lc.contains("applemusic") || lc.contains("itunes") {
        "Apple Music".into()
    } else if lc.contains("qobuz") {
        "Qobuz".into()
    } else if lc.contains("musicbee") {
        "MusicBee".into()
    } else if lc.contains("foobar") {
        "Foobar2000".into()
    } else if lc.contains("vlc") {
        "VLC".into()
    } else if lc.contains("chrome") {
        "Chrome".into()
    } else if lc.contains("msedge") || lc.contains("edge") {
        "Edge".into()
    } else if lc.contains("firefox") {
        "Firefox".into()
    } else if lc.contains("brave") {
        "Brave".into()
    } else {
        clean_field(app_id.split(['\\', '/', '!']).next_back().unwrap_or(""))
            .trim_end_matches(".exe")
            .to_string()
    }
}

fn is_music_app(app_id: &str) -> bool {
    let lc = app_id.to_ascii_lowercase();
    lc.contains("spotify")
        || lc.contains("tidal")
        || lc.contains("applemusic")
        || lc.contains("qobuz")
        || lc.contains("musicbee")
        || lc.contains("foobar")
        || lc.contains("aimp")
        || lc.contains("vlc")
}

// Sticky intelligent SMTC session selector shared between metadata sync and IR remote commands
struct SessionSelector {
    pin_app: String,
    active_app: String,
    published: Option<SmtcSession>,
}

impl SessionSelector {
    fn new(pin_app: String) -> Self {
        Self {
            pin_app: pin_app.to_ascii_lowercase(),
            active_app: String::new(),
            published: None,
        }
    }

    fn select(&mut self, mgr: &SmtcManager) -> Option<SmtcSession> {
        let mut sessions = Vec::new();
        if let Ok(list) = mgr.GetSessions() {
            for i in 0..list.Size().unwrap_or(0) {
                if let Ok(s) = list.GetAt(i) {
                    let app = s
                        .SourceAppUserModelId()
                        .map(|x| x.to_string_lossy())
                        .unwrap_or_default();
                    let st = s
                        .GetPlaybackInfo()
                        .and_then(|p| p.PlaybackStatus())
                        .ok();
                    sessions.push((s, app, st));
                }
            }
        }

        // Keep the same browser tab when Windows changes enumeration order.
        if let Some(current) = &self.published {
            sessions.sort_by_key(|(s, _, _)| s != current);
        }
        // 1. Explicit --app pin wins
        if !self.pin_app.is_empty() {
            if let Some((s, app, _)) = sessions
                .iter()
                .find(|(_, a, st)| {
                    *st == Some(PlaybackStatus::Playing)
                        && a.to_ascii_lowercase().contains(&self.pin_app)
                })
                .or_else(|| {
                    sessions
                        .iter()
                        .find(|(_, a, _)| a.to_ascii_lowercase().contains(&self.pin_app))
                })
            {
                self.active_app = app.clone();
                return Some(s.clone());
            }
        }

        // 2. Sticky: keep currently active session while it is STILL Playing
        if !self.active_app.is_empty() {
            if let Some((s, _, _)) = sessions.iter().find(|(_, a, st)| {
                *a == self.active_app && *st == Some(PlaybackStatus::Playing)
            }) {
                return Some(s.clone());
            }
        }

        // 3. Prefer a Playing dedicated music player over browser tabs
        if let Some((s, app, _)) = sessions
            .iter()
            .find(|(_, a, st)| *st == Some(PlaybackStatus::Playing) && is_music_app(a))
        {
            self.active_app = app.clone();
            return Some(s.clone());
        }

        // 4. Any Playing session (preferring Windows current session if playing)
        if let Ok(cur) = mgr.GetCurrentSession() {
            if cur.GetPlaybackInfo().and_then(|p| p.PlaybackStatus()).ok()
                == Some(PlaybackStatus::Playing)
            {
                self.active_app = cur
                    .SourceAppUserModelId()
                    .map(|x| x.to_string_lossy())
                    .unwrap_or_default();
                return Some(cur);
            }
        }
        if let Some((s, app, _)) = sessions
            .iter()
            .find(|(_, _, st)| *st == Some(PlaybackStatus::Playing))
        {
            self.active_app = app.clone();
            return Some(s.clone());
        }

        // 5. Retain previously active session while Paused so K15 remote Play resumes it
        if !self.active_app.is_empty() {
            if let Some((s, _, _)) = sessions
                .iter()
                .find(|(_, a, st)| *a == self.active_app && *st == Some(PlaybackStatus::Paused))
            {
                return Some(s.clone());
            }
        }

        // 6. Fallback to Windows current session
        if let Ok(cur) = mgr.GetCurrentSession() {
            self.active_app = cur
                .SourceAppUserModelId()
                .map(|x| x.to_string_lossy())
                .unwrap_or_default();
            return Some(cur);
        }
        None
    }
}

fn fnv1a_64(data: &[u8]) -> u64 {
    let mut h: u64 = 0xcbf29ce484222325;
    for &b in data {
        h ^= b as u64;
        h = h.wrapping_mul(0x100000001b3);
    }
    h
}

fn read_thumb_bytes(thumb: &IRandomAccessStreamReference) -> Option<Vec<u8>> {
    let stream = thumb.OpenReadAsync().ok()?.get().ok()?;
    let total = stream.Size().ok()? as usize;
    if total == 0 || total > 10 * 1024 * 1024 {
        return None;
    }
    let input = stream.GetInputStreamAt(0).ok()?;
    let reader = DataReader::CreateDataReader(&input).ok()?;
    let mut raw = Vec::with_capacity(total);
    while raw.len() < total {
        let remain = (total - raw.len()).min(65536) as u32;
        let got = reader.LoadAsync(remain).ok()?.get().ok()? as usize;
        if got == 0 {
            break;
        }
        let start = raw.len();
        raw.resize(start + got, 0);
        reader.ReadBytes(&mut raw[start..]).ok()?;
    }
    if raw.is_empty() { None } else { Some(raw) }
}

fn encode_thumb_jpeg240(raw: &[u8]) -> Option<Vec<u8>> {
    let img = image::load_from_memory(raw).ok()?;
    let rgb = img.to_rgb8();
    let (w, h) = (rgb.width(), rgb.height());
    if w == 0 || h == 0 {
        return None;
    }

    // Trim top/bottom pure-black letterbox bars (e.g. YouTube 480x360 hqdefault thumbnails)
    let mut y0 = 0u32;
    let mut y1 = h;
    let max_trim = h / 4;
    let is_dark_row = |y: u32| -> bool {
        let step = (w / 24).max(1);
        let mut x = 0;
        while x < w {
            let p = rgb.get_pixel(x, y).0;
            if p[0] > 14 || p[1] > 14 || p[2] > 14 {
                return false;
            }
            x += step;
        }
        true
    };
    while y0 < max_trim && is_dark_row(y0) {
        y0 += 1;
    }
    while y1 > h - max_trim && y1 > y0 + 16 && is_dark_row(y1 - 1) {
        y1 -= 1;
    }
    let ch = y1 - y0;

    // Center-crop to square and resize cleanly to 240x240 Baseline JPEG
    let side = w.min(ch);
    let cx = (w - side) / 2;
    let cy = y0 + (ch - side) / 2;
    let cropped = image::imageops::crop_imm(&rgb, cx, cy, side, side).to_image();
    let resized = image::imageops::resize(&cropped, 240, 240, FilterType::Triangle);

    let mut out = Vec::with_capacity(24 * 1024);
    let mut enc = JpegEncoder::new_with_quality(Cursor::new(&mut out), 82);
    enc.encode_image(&resized).ok()?;
    if out.len() <= 256 * 1024 {
        Some(out)
    } else {
        None
    }
}

fn winrt_ticks_to_unix_ms(universal_time: i64) -> Option<i64> {
    // Windows FILETIME epoch: 1601-01-01 -> 1970-01-01 = 11644473600 seconds
    const EPOCH_DIFF_100NS: i64 = 116_444_736_000_000_000;
    if universal_time <= EPOCH_DIFF_100NS {
        return None;
    }
    Some((universal_time - EPOCH_DIFF_100NS) / 10_000)
}

fn now_unix_ms() -> i64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_millis() as i64)
        .unwrap_or(0)
}

fn send_line(w: &mut TcpStream, line: &str) -> std::io::Result<()> {
    w.write_all(line.as_bytes())?;
    w.write_all(b"\n")?;
    w.flush()
}

// RAII owner for SMTC session event subscriptions (automatically revokes tokens on switch/drop)
struct SessionHooks {
    sess: SmtcSession,
    media_tok: Option<EventRegistrationToken>,
    pb_tok: Option<EventRegistrationToken>,
    tl_tok: Option<EventRegistrationToken>,
}

impl SessionHooks {
    fn attach(sess: SmtcSession, wake: &Arc<(Mutex<u32>, Condvar)>) -> Self {
        let w1 = wake.clone();
        let media_tok = sess
            .MediaPropertiesChanged(&TypedEventHandler::new(move |_, _| {
                signal_wake(&w1, WAKE_MEDIA);
                Ok(())
            }))
            .ok();
        let w2 = wake.clone();
        let pb_tok = sess
            .PlaybackInfoChanged(&TypedEventHandler::new(move |_, _| {
                signal_wake(&w2, WAKE_PLAYBACK);
                Ok(())
            }))
            .ok();
        let w3 = wake.clone();
        let tl_tok = sess
            .TimelinePropertiesChanged(&TypedEventHandler::new(move |_, _| {
                signal_wake(&w3, WAKE_TIMELINE);
                Ok(())
            }))
            .ok();
        Self {
            sess,
            media_tok,
            pb_tok,
            tl_tok,
        }
    }
}

impl Drop for SessionHooks {
    fn drop(&mut self) {
        if let Some(t) = self.media_tok.take() {
            let _ = self.sess.RemoveMediaPropertiesChanged(t);
        }
        if let Some(t) = self.pb_tok.take() {
            let _ = self.sess.RemovePlaybackInfoChanged(t);
        }
        if let Some(t) = self.tl_tok.take() {
            let _ = self.sess.RemoveTimelinePropertiesChanged(t);
        }
    }
}

fn read_line_bounded<R: BufRead>(
    reader: &mut R,
    out: &mut String,
    max_bytes: usize,
) -> std::io::Result<usize> {
    out.clear();
    let mut limited = reader.take(max_bytes as u64);
    let n = limited.read_line(out)?;
    if n == max_bytes && !out.ends_with('\n') {
        // Allocation-free bounded discard until newline
        loop {
            let buf = reader.fill_buf()?;
            if buf.is_empty() {
                break;
            }
            if let Some(pos) = buf.iter().position(|&b| b == b'\n') {
                reader.consume(pos + 1);
                break;
            }
            let len = buf.len();
            reader.consume(len);
        }
        out.clear();
    }
    Ok(n)
}

fn handle_cmd(
    selector: &Arc<Mutex<SessionSelector>>,
    cmd: &str,
    wake: &Arc<(Mutex<u32>, Condvar)>,
) {
    // Controls are bound to the last published session, never to a fresh enumeration.
    let sess = selector.lock().unwrap().published.clone();
    if let Some(sess) = sess {
        let c = cmd.trim();
        if let Some(ms_str) = c.strip_prefix('S') {
            if let Ok(ms) = ms_str.parse::<i64>() {
                if !sess.GetPlaybackInfo().and_then(|p| p.Controls())
                    .and_then(|c| c.IsPlaybackPositionEnabled()).unwrap_or(false) {
                    return;
                }
                let ticks = ms.max(0).saturating_mul(10_000);
                let _ = sess
                    .TryChangePlaybackPositionAsync(ticks)
                    .and_then(|op| op.get());
                signal_wake(wake, WAKE_SEEK);
            }
            return;
        }
        match c {
            "p" => {
                let _ = sess.TryTogglePlayPauseAsync().and_then(|op| op.get());
                signal_wake(wake, WAKE_PLAYBACK);
            }
            "n" => {
                let _ = sess.TrySkipNextAsync().and_then(|op| op.get());
                signal_wake(wake, WAKE_MEDIA);
            }
            "b" => {
                let _ = sess.TrySkipPreviousAsync().and_then(|op| op.get());
                signal_wake(wake, WAKE_MEDIA);
            }
            _ => {}
        }
    }
}

fn signal_wake(wake: &Arc<(Mutex<u32>, Condvar)>, flags: u32) {
    let (lock, cv) = &**wake;
    *lock.lock().unwrap() |= flags;
    cv.notify_all();
}

fn main() {
    let mut host = std::env::var("K15_HOST").unwrap_or_default();
    let mut port: u16 = 15442;
    let mut fft_port: u16 = 15443;
    let mut device_pref = std::env::var("K15_DEVICE").unwrap_or_else(|_| "k15".to_string());
    let mut pin_app = std::env::var("K15_APP").unwrap_or_default();

    let args: Vec<String> = std::env::args().collect();
    let mut i = 1;
    while i < args.len() {
        match args[i].as_str() {
            "--host" | "-h" if i + 1 < args.len() => {
                host = args[i + 1].clone();
                i += 2;
            }
            "--port" | "-p" if i + 1 < args.len() => {
                port = args[i + 1].parse().unwrap_or(15442);
                i += 2;
            }
            "--fft-port" if i + 1 < args.len() => {
                fft_port = args[i + 1].parse().unwrap_or(15443);
                i += 2;
            }
            "--device" if i + 1 < args.len() => {
                device_pref = args[i + 1].clone();
                i += 2;
            }
            "--app" if i + 1 < args.len() => {
                pin_app = args[i + 1].clone();
                i += 2;
            }
            "--version" | "-V" => {
                println!("k15-pc-sync {}", env!("CARGO_PKG_VERSION"));
                return;
            }
            _ => i += 1,
        }
    }
    if host.is_empty() {
        return;
    }

    let _com = ComGuard::new();

    if !_com.inited { std::process::exit(1); }
    let mgr = loop {
        match SmtcManager::RequestAsync().and_then(|op| op.get()) {
            Ok(m) => break m,
            Err(_) => thread::sleep(Duration::from_secs(2)),
        }
    };

    // Event-scoped wakeup bitmask (0% idle CPU, avoids re-reading thumbnails on timeline ticks!)
    let wake = Arc::new((Mutex::new(WAKE_SESSION | WAKE_MEDIA), Condvar::new()));
    {
        let w1 = wake.clone();
        let _ = mgr.CurrentSessionChanged(&TypedEventHandler::new(move |_, _| {
            signal_wake(&w1, WAKE_SESSION | WAKE_MEDIA);
            Ok(())
        }));
        let w2 = wake.clone();
        let _ = mgr.SessionsChanged(&TypedEventHandler::new(move |_, _| {
            signal_wake(&w2, WAKE_SESSION | WAKE_MEDIA);
            Ok(())
        }));
    }

    let mix_label = Arc::new(Mutex::new(String::new()));
    let fft = Arc::new(WasapiFft::new(device_pref, mix_label.clone()));
    let selector = Arc::new(Mutex::new(SessionSelector::new(pin_app)));
    let mut hooked: Option<SessionHooks> = None;
    let addr = format!("{}:{}", host, port);

    loop {
        let mut stream = match TcpStream::connect(&addr) {
            Ok(s) => s,
            Err(_) => {
                thread::sleep(Duration::from_secs(3));
                continue;
            }
        };
        let _ = stream.set_nodelay(true);
        let _ = stream.set_write_timeout(Some(Duration::from_secs(3)));

        let alive = Arc::new(AtomicBool::new(true));
        let rx_alive = alive.clone();
        let rx_fft = fft.clone();
        let rx_host = host.clone();
        let rx_wake = wake.clone();
        let rx_sel = selector.clone();

        let reader_handle = stream.try_clone().ok().map(|rs| {
            thread::spawn(move || {
                let _com = ComGuard::new();
                if !_com.inited {
                    rx_alive.store(false, Ordering::SeqCst);
                    signal_wake(&rx_wake, WAKE_SESSION);
                    return;
                }
                let mut br = BufReader::new(rs);
                let mut line = String::new();
                while rx_alive.load(Ordering::Relaxed) {
                    match read_line_bounded(&mut br, &mut line, 512) {
                        Ok(0) | Err(_) => break,
                        Ok(_) => {
                            let s = line.trim();
                            if let Some(cmd) = s.strip_prefix("CMD ") {
                                handle_cmd(&rx_sel, cmd, &rx_wake);
                            } else if s == "FFT 1" {
                                rx_fft.start(rx_host.clone(), fft_port);
                            } else if s == "FFT 0" {
                                rx_fft.stop();
                            }
                        }
                    }
                }
                rx_alive.store(false, Ordering::SeqCst);
                rx_fft.stop();
                signal_wake(&rx_wake, WAKE_SESSION);
            })
        });

        selector.lock().unwrap().published = None;
        let mut last_rate = 0;
        let mut props_retry: Option<Instant> = None;
        let mut last_mix_check: Option<Instant> = None;
        let mut last_state = String::new();
        let mut last_meta_key = String::new();
        let mut last_info_line = String::new();
        let mut last_track_key = String::new();
        let mut last_title = String::new();
        let mut last_artist = String::new();
        let mut last_album = String::new();
        let mut last_thumb_hash: u64 = 0;
        let mut track_changed_at = Instant::now();
        let mut art_retry_stage: usize = 0;
        let mut next_art_check: Option<Instant> = None;
        let mut seek_verify_at: Option<Instant> = None;
        let mut cover_cleared = true;
        let mut last_pos_ms: i64 = -1;
        let mut last_pos_at = Instant::now();
        let mut last_ping = Instant::now();

        // Force full initial sync on connect
        signal_wake(&wake, WAKE_SESSION | WAKE_MEDIA | WAKE_PLAYBACK | WAKE_TIMELINE);

        while alive.load(Ordering::Relaxed) {
            let flags = {
                let (lock, _) = &*wake;
                let mut g = lock.lock().unwrap();
                let f = *g;
                *g = 0;
                f
            };
            if (flags & WAKE_SEEK) != 0 {
                seek_verify_at = Some(Instant::now() + Duration::from_millis(150));
            }
            let seek_due = seek_verify_at
                .map(|t| Instant::now() >= t)
                .unwrap_or(false);
            if seek_due {
                seek_verify_at = None;
            }
            let art_retry_due = next_art_check
                .map(|t| Instant::now() >= t)
                .unwrap_or(false);

            let active_sess = selector.lock().unwrap().select(&mgr);
            if let Some(sess) = active_sess {
                let same_session = hooked.as_ref().map(|h| h.sess == sess).unwrap_or(false);
                if !same_session {
                    selector.lock().unwrap().published = None;
                    last_meta_key.clear();
                    last_track_key.clear();
                    last_title.clear();
                    last_artist.clear();
                    last_album.clear();
                    next_art_check = None;
                    if !cover_cleared {
                        if send_line(&mut stream, "COVER 0").is_err() { break; }
                        last_thumb_hash = 0;
                        cover_cleared = true;
                    }
                    hooked = Some(SessionHooks::attach(sess.clone(), &wake));
                }

                let pb_info = sess.GetPlaybackInfo().ok();
                let st_str = match pb_info.as_ref().and_then(|p| p.PlaybackStatus().ok()) {
                    Some(PlaybackStatus::Playing) => "playing",
                    Some(PlaybackStatus::Paused) => "paused",
                    _ => "stopped",
                };
                let rate_f64 = pb_info
                    .as_ref()
                    .and_then(|p| p.PlaybackRate().ok())
                    .and_then(|r| r.Value().ok())
                    .filter(|&v| v.is_finite() && (0.25..=4.0).contains(&v))
                    .unwrap_or(1.0);
                let rate_milli = (rate_f64 * 1000.0).round() as u32;
                let can_seek = pb_info
                    .as_ref()
                    .and_then(|p| p.Controls().ok())
                    .and_then(|c| c.IsPlaybackPositionEnabled().ok())
                    .unwrap_or(true);
                let raw_app = sess
                    .SourceAppUserModelId()
                    .map(|s| s.to_string_lossy())
                    .unwrap_or_default();
                let source_name = friendly_source_name(&raw_app);
                if fft.running.load(Ordering::Relaxed) {
                    last_mix_check = None;
                } else if last_mix_check.is_none_or(|t| t.elapsed() >= Duration::from_secs(15)) {
                    let label = unsafe { idle_mix_label(&fft.device_pref) }.unwrap_or_default();
                    if !fft.running.load(Ordering::Relaxed) {
                        *mix_label.lock().unwrap() = label;
                    }
                    last_mix_check = Some(Instant::now());
                }
                let fmt_str = mix_label.lock().unwrap().clone();

                let (mut dur_ms, mut pos_ms) = (0i64, 0i64);
                if let Ok(tl) = sess.GetTimelineProperties() {
                    if let Ok(end) = tl.EndTime() {
                        dur_ms = (end.Duration / 10_000).max(0);
                    }
                    if let Ok(pos) = tl.Position() {
                        pos_ms = (pos.Duration / 10_000).max(0);
                    }
                    if st_str == "playing" {
                        if let Ok(lu) = tl.LastUpdatedTime() {
                            if let Some(lu_ms) = winrt_ticks_to_unix_ms(lu.UniversalTime) {
                                let delta = now_unix_ms() - lu_ms;
                                if delta > 0 && delta < 3_600_000 {
                                    pos_ms += ((delta as f64) * rate_f64).round() as i64;
                                    if dur_ms > 0 && pos_ms > dur_ms {
                                        pos_ms = dur_ms;
                                    }
                                }
                            }
                        }
                    }
                }

                // Fetch SMTC media properties ONLY on media/session events, new session, or delayed Chrome art retry
                let want_props = !same_session
                    || props_retry.is_some_and(|t| Instant::now() >= t)
                    || (flags & (WAKE_MEDIA | WAKE_SESSION)) != 0
                    || art_retry_due;
                let mut fetched_props = None;
                if want_props {
                    if let Ok(props) = sess.TryGetMediaPropertiesAsync().and_then(|op| op.get()) {
                        last_title = clean_field(&props.Title().map(|s| s.to_string_lossy()).unwrap_or_default());
                        last_artist = clean_field(&props.Artist().map(|s| s.to_string_lossy()).unwrap_or_default());
                        last_album = clean_field(&props.AlbumTitle().map(|s| s.to_string_lossy()).unwrap_or_default());
                        fetched_props = Some(props);
                        props_retry = None;
                    } else {
                        props_retry = Some(Instant::now() + Duration::from_millis(1500));
                    }
                }

                let track_key = format!("{}|{}|{}", last_title, last_artist, last_album);
                let meta_key = format!("{}|{}", dur_ms, track_key);

                let mut pos_jumped = false;
                if last_pos_ms >= 0 {
                    if st_str == "playing" {
                        let expected = last_pos_ms
                            + ((last_pos_at.elapsed().as_millis() as f64) * rate_f64).round() as i64;
                        if (pos_ms - expected).abs() > 2500 {
                            pos_jumped = true;
                        }
                    } else if (pos_ms - last_pos_ms).abs() > 500 {
                        pos_jumped = true;
                    }
                }

                let info_line = format!(
                    "INFO {}|{}|{}|{}",
                    rate_milli,
                    if can_seek { 1 } else { 0 },
                    clean_field(&source_name),
                    clean_field(&fmt_str)
                );
                if info_line != last_info_line {
                    if send_line(&mut stream, &info_line).is_err() {
                        break;
                    }
                    last_info_line = info_line;
                }

                if seek_due || last_rate != rate_milli || meta_key != last_meta_key || pos_jumped || st_str != last_state {
                    let line = format!(
                        "META {}|{}|{}|{}|{}",
                        dur_ms, pos_ms, last_title, last_artist, last_album
                    );
                    if send_line(&mut stream, &line).is_err() {
                        break;
                    }
                    last_meta_key = meta_key;
                    last_rate = rate_milli;
                    last_pos_ms = pos_ms;
                    last_pos_at = Instant::now();
                }

                if st_str != last_state {
                    if send_line(&mut stream, &format!("STATE {}", st_str)).is_err() {
                        break;
                    }
                    last_state = st_str.to_string();
                }

                selector.lock().unwrap().published = Some(sess.clone());
                let track_changed = track_key != last_track_key;
                if track_changed {
                    last_track_key = track_key;
                    track_changed_at = Instant::now();
                    art_retry_stage = 0;
                    // Delayed retries catch late-arriving Chrome/YouTube thumbnails without constant polling!
                    next_art_check = Some(Instant::now() + Duration::from_millis(250));
                } else if art_retry_due {
                    const RETRY_MS: [u64; 4] = [250, 750, 1500, 3000];
                    art_retry_stage += 1;
                    next_art_check = RETRY_MS
                        .get(art_retry_stage)
                        .map(|&ms| track_changed_at + Duration::from_millis(ms));
                }

                if let Some(props) = fetched_props {
                    if !last_title.is_empty() {
                        if let Some(raw) = props.Thumbnail().ok().and_then(|t| read_thumb_bytes(&t)) {
                            let h = fnv1a_64(&raw);
                            if h != last_thumb_hash {
                                if let Some(jpg) = encode_thumb_jpeg240(&raw) {
                                    if send_line(&mut stream, &format!("COVER {}", jpg.len())).is_err()
                                        || stream.write_all(&jpg).is_err()
                                        || stream.flush().is_err()
                                    {
                                        break;
                                    }
                                    last_thumb_hash = h;
                                    cover_cleared = false;
                                }
                            }
                        } else if !cover_cleared
                            && track_changed_at.elapsed() >= Duration::from_millis(1200)
                        {
                            if send_line(&mut stream, "COVER 0").is_err() {
                                break;
                            }
                            last_thumb_hash = 0;
                            cover_cleared = true;
                        }
                    }
                }
            } else {
                selector.lock().unwrap().published = None;
                if last_state != "stopped" {
                    if send_line(&mut stream, "STATE stopped").is_err() { break; }
                    last_state = "stopped".to_string();
                }
                if !cover_cleared {
                    if send_line(&mut stream, "COVER 0").is_err() { break; }
                    cover_cleared = true;
                }
                last_thumb_hash = 0;
                last_meta_key.clear();
                last_track_key.clear();
                last_info_line.clear();
                last_pos_ms = -1;
                last_rate = 0;
                next_art_check = None;
                seek_verify_at = None;
                props_retry = None;
                hooked = None;
            }

            if last_ping.elapsed() >= Duration::from_secs(5) {
                if send_line(&mut stream, "PING").is_err() {
                    break;
                }
                last_ping = Instant::now();
            }

            // Compute exact sleep duration until next scheduled retry, seek verify, or 1.5 s fallback
            let mut wait_dur = Duration::from_millis(1500);
            let now_i = Instant::now();
            if let Some(t) = seek_verify_at {
                wait_dur = wait_dur.min(t.saturating_duration_since(now_i).max(Duration::from_millis(10)));
            }
            if let Some(t) = next_art_check {
                wait_dur = wait_dur.min(t.saturating_duration_since(now_i).max(Duration::from_millis(20)));
            }

            let (lock, cv) = &*wake;
            let guard = lock.lock().unwrap();
            if *guard == 0 {
                let _ = cv.wait_timeout(guard, wait_dur).unwrap();
            }
        }

        alive.store(false, Ordering::SeqCst);
        fft.stop();
        let _ = stream.shutdown(std::net::Shutdown::Both);
        if let Some(h) = reader_handle {
            let _ = h.join();
        }
        thread::sleep(Duration::from_secs(2));
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_clean_field() {
        assert_eq!(clean_field("  Song | Name\r\n "), "Song   Name");
        assert_eq!(clean_field("Beyoncé — 坂本龍一"), "Beyoncé — 坂本龍一");
    }

    #[test]
    fn test_fnv1a_changes_on_byte_flip() {
        let a = fnv1a_64(b"cover-a");
        let b = fnv1a_64(b"cover-b");
        assert_ne!(a, b);
        assert_eq!(a, fnv1a_64(b"cover-a"));
    }

    #[test]
    fn test_read_line_bounded_discards_overlong() {
        let data = format!("CMD p\n{}\nFFT 1\n", "A".repeat(1024));
        let mut br = BufReader::new(Cursor::new(data.as_bytes()));
        let mut line = String::new();
        assert!(read_line_bounded(&mut br, &mut line, 512).unwrap() > 0);
        assert_eq!(line.trim(), "CMD p");
        assert!(read_line_bounded(&mut br, &mut line, 512).unwrap() > 0);
        assert!(line.is_empty()); // overlong line discarded cleanly
        assert!(read_line_bounded(&mut br, &mut line, 512).unwrap() > 0);
        assert_eq!(line.trim(), "FFT 1");
    }

    #[test]
    fn test_adaptive_nfft_and_source_names() {
        assert_eq!(choose_nfft(44_100.0), 1024);
        assert_eq!(choose_nfft(48_000.0), 1024);
        assert_eq!(choose_nfft(96_000.0), 2048);
        assert_eq!(choose_nfft(192_000.0), 4096);
        assert_eq!(choose_nfft(384_000.0), 8192);
        assert_eq!(friendly_source_name("Spotify.exe"), "Spotify");
        assert_eq!(friendly_source_name("chrome.exe"), "Chrome");
        assert_eq!(friendly_source_name("TIDAL.exe"), "TIDAL");
        assert!(is_music_app("Spotify.exe"));
        assert!(!is_music_app("chrome.exe"));
    }

    #[test]
    fn targeting_and_mix() {
        assert!(!matches_device("FiiO USB DAC", "k15"));
        assert!(!matches_device("FiiO K150", "k15"));
        assert!(matches_device("Speakers (FiiO K15)", "k15"));
        assert!(!matches_device("Headphones", "auto"));
        assert!(matches_device("Headphones", "phones"));
        assert_eq!(format_mix(44100), "Windows Mix 44.1K");
        assert_eq!(format_mix(192000), "Windows Mix 192K");
    }

    #[test]
    fn test_stereo_packed_fft_channel_isolation() {
        // Left-only pure sine wave at bin 16 (~750 Hz @ 48 kHz); Right = digital silence
        for rate in [44_100, 48_000, 96_000, 192_000, 384_000] {
        let nfft = choose_nfft(rate as f64);
        let mut re = vec![0.0f32; nfft];
        let mut im = vec![0.0f32; nfft];
        let k_tone = 16usize;
        for i in 0..nfft {
            let w = 0.5 * (1.0 - (2.0 * PI * (i as f32) / ((nfft - 1) as f32)).cos());
            re[i] = (2.0 * PI * (k_tone as f32) * (i as f32) / (nfft as f32)).sin() * w;
            im[i] = 0.0;
        }
        fft_radix2(&mut re, &mut im);
        let nk = nfft - k_tone;
        let lr = 0.5 * (re[k_tone] + re[nk]);
        let li = 0.5 * (im[k_tone] - im[nk]);
        let rr = 0.5 * (im[k_tone] + im[nk]);
        let ri = 0.5 * (re[nk] - re[k_tone]);
        let pwr_l = lr * lr + li * li;
        let pwr_r = rr * rr + ri * ri;
        assert!(pwr_l > 1000.0);
        assert!(pwr_r < pwr_l * 1e-6); // > 60 dB stereo isolation
        }
    }
}
