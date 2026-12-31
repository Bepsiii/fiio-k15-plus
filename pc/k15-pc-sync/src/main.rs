#![windows_subsystem = "windows"]

use std::f32::consts::PI;
use std::io::{BufRead, BufReader, Cursor, Write};
use std::net::{TcpStream, UdpSocket};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread;
use std::time::{Duration, Instant, SystemTime, UNIX_EPOCH};

use image::codecs::jpeg::JpegEncoder;
use image::imageops::FilterType;
use windows::Foundation::TypedEventHandler;
use windows::Media::Control::{
    GlobalSystemMediaTransportControlsSession as SmtcSession,
    GlobalSystemMediaTransportControlsSessionManager as SmtcManager,
    GlobalSystemMediaTransportControlsSessionPlaybackStatus as PlaybackStatus,
};
use windows::Storage::Streams::{DataReader, IRandomAccessStreamReference};
use windows::Win32::Media::Audio::{
    eConsole, eRender, IAudioCaptureClient, IAudioClient, IMMDeviceEnumerator, MMDeviceEnumerator,
    AUDCLNT_BUFFERFLAGS_SILENT, AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK,
    WAVEFORMATEX,
};
use windows::Win32::System::Com::{
    CoCreateInstance, CoInitializeEx, CoTaskMemFree, CoUninitialize, CLSCTX_ALL,
    COINIT_MULTITHREADED,
};

const NFFT: usize = 1024;
const NBANDS: usize = 64;
const FFT_MAGIC: u32 = 0x4B313553; // "K15S"

// ---------- Fast On-Demand Windows WASAPI Loopback -> 50 fps Stereo FFT ----------

struct WasapiFft {
    running: Arc<AtomicBool>,
    handle: Mutex<Option<thread::JoinHandle<()>>>,
}

impl WasapiFft {
    fn new() -> Self {
        Self {
            running: Arc::new(AtomicBool::new(false)),
            handle: Mutex::new(None),
        }
    }

    fn start(&self, host: String, port: u16) {
        if self.running.swap(true, Ordering::SeqCst) {
            return;
        }
        let running = self.running.clone();
        let h = thread::spawn(move || fft_worker(running, host, port));
        *self.handle.lock().unwrap() = Some(h);
    }

    fn stop(&self) {
        self.running.store(false, Ordering::SeqCst);
        if let Some(h) = self.handle.lock().unwrap().take() {
            let _ = h.join();
        }
    }
}

fn fft_radix2(re: &mut [f32; NFFT], im: &mut [f32; NFFT]) {
    let mut j = 0usize;
    for i in 1..NFFT {
        let mut bit = NFFT >> 1;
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
    while len <= NFFT {
        let ang = -2.0 * std::f64::consts::PI / (len as f64);
        let wlr = ang.cos() as f32;
        let wli = ang.sin() as f32;
        let half = len >> 1;
        let mut i = 0;
        while i < NFFT {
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

fn fft_worker(running: Arc<AtomicBool>, host: String, port: u16) {
    unsafe {
        let _ = CoInitializeEx(None, COINIT_MULTITHREADED);
    }

    let mut hann = [0.0f32; NFFT];
    for (i, h) in hann.iter_mut().enumerate() {
        *h = 0.5 * (1.0 - (2.0 * PI * (i as f32) / ((NFFT - 1) as f32)).cos());
    }

    let mut ring_l = [0.0f32; NFFT];
    let mut ring_r = [0.0f32; NFFT];
    let mut re = [0.0f32; NFFT];
    let mut im = [0.0f32; NFFT];
    let mut pkt = [0u8; 4 + NBANDS * 8];
    pkt[0..4].copy_from_slice(&FFT_MAGIC.to_le_bytes());

    let udp = match UdpSocket::bind("0.0.0.0:0") {
        Ok(u) => u,
        Err(_) => {
            unsafe { CoUninitialize() };
            return;
        }
    };
    let dest = format!("{}:{}", host, port);

    while running.load(Ordering::Relaxed) {
        let ok = unsafe { run_wasapi_session(&running, &udp, &dest, &hann, &mut ring_l, &mut ring_r, &mut re, &mut im, &mut pkt) };
        if !ok && running.load(Ordering::Relaxed) {
            thread::sleep(Duration::from_millis(250));
        }
    }

    unsafe {
        CoUninitialize();
    }
}

unsafe fn run_wasapi_session(
    running: &Arc<AtomicBool>,
    udp: &UdpSocket,
    dest: &str,
    hann: &[f32; NFFT],
    ring_l: &mut [f32; NFFT],
    ring_r: &mut [f32; NFFT],
    re: &mut [f32; NFFT],
    im: &mut [f32; NFFT],
    pkt: &mut [u8; 4 + NBANDS * 8],
) -> bool {
    let enumerator: IMMDeviceEnumerator =
        match CoCreateInstance(&MMDeviceEnumerator, None, CLSCTX_ALL) {
            Ok(e) => e,
            Err(_) => return false,
        };
    let device = match enumerator.GetDefaultAudioEndpoint(eRender, eConsole) {
        Ok(d) => d,
        Err(_) => return false,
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
    let is_float = fmt.wFormatTag == 3 || (fmt.wFormatTag == 0xFFFE && bps == 32);

    let init_res = client.Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        1_000_000, // 100 ms buffer
        0,
        fmt_ptr,
        None,
    );
    CoTaskMemFree(Some(fmt_ptr as *const _));
    if init_res.is_err() {
        return false;
    }

    let capture: IAudioCaptureClient = match client.GetService() {
        Ok(c) => c,
        Err(_) => return false,
    };
    if client.Start().is_err() {
        return false;
    }

    // Precompute 64 log-spaced band bin ranges (28 Hz .. 18 kHz) matching k15-vumeter
    let mut b0 = [1usize; NBANDS];
    let mut b1 = [1usize; NBANDS];
    let mut tilt = [0.0f32; NBANDS];
    let f_min = 28.0f64;
    let f_max = 18000.0f64.min(sr * 0.48);
    for b in 0..NBANDS {
        let f_lo = f_min * (f_max / f_min).powf(b as f64 / NBANDS as f64);
        let f_hi = f_min * (f_max / f_min).powf((b + 1) as f64 / NBANDS as f64);
        let f_mid = (f_lo * f_hi).sqrt();
        let k0 = ((f_lo * NFFT as f64 / sr).floor() as usize).max(1);
        let k1 = ((f_hi * NFFT as f64 / sr).ceil() as usize)
            .max(k0)
            .min(NFFT / 2 - 1);
        b0[b] = k0;
        b1[b] = k1;
        tilt[b] = if f_mid > 180.0 {
            (2.8 * (f_mid / 180.0).log2()) as f32
        } else {
            0.0
        };
    }

    let mut wr = 0usize;
    let mut last_send = Instant::now();
    let scale = 1.0f32 / (NFFT as f32 * 0.25);
    let scale2 = scale * scale;

    while running.load(Ordering::Relaxed) {
        let mut next_pkt = match capture.GetNextPacketSize() {
            Ok(n) => n,
            Err(_) => break,
        };
        while next_pkt > 0 && running.load(Ordering::Relaxed) {
            let mut data_ptr = std::ptr::null_mut();
            let mut frames = 0u32;
            let mut flags = 0u32;
            if capture
                .GetBuffer(&mut data_ptr, &mut frames, &mut flags, None, None)
                .is_err()
            {
                break;
            }
            if (flags & (AUDCLNT_BUFFERFLAGS_SILENT.0 as u32)) != 0 || data_ptr.is_null() {
                for _ in 0..frames {
                    ring_l[wr] = 0.0;
                    ring_r[wr] = 0.0;
                    wr = (wr + 1) & (NFFT - 1);
                }
            } else {
                let bytes = (frames as usize) * block_align;
                let slice = std::slice::from_raw_parts(data_ptr, bytes);
                for f in 0..(frames as usize) {
                    let off = f * block_align;
                    let (sl, sr_s) = if is_float && bps == 32 && off + 4 <= bytes {
                        let l = f32::from_le_bytes(slice[off..off + 4].try_into().unwrap());
                        let r = if ch > 1 && off + 8 <= bytes {
                            f32::from_le_bytes(slice[off + 4..off + 8].try_into().unwrap())
                        } else {
                            l
                        };
                        (l, r)
                    } else if bps == 16 && off + 2 <= bytes {
                        let l = i16::from_le_bytes(slice[off..off + 2].try_into().unwrap()) as f32
                            / 32768.0;
                        let r = if ch > 1 && off + 4 <= bytes {
                            i16::from_le_bytes(slice[off + 2..off + 4].try_into().unwrap()) as f32
                                / 32768.0
                        } else {
                            l
                        };
                        (l, r)
                    } else {
                        (0.0, 0.0)
                    };
                    ring_l[wr] = sl;
                    ring_r[wr] = sr_s;
                    wr = (wr + 1) & (NFFT - 1);
                }
            }
            let _ = capture.ReleaseBuffer(frames);
            next_pkt = match capture.GetNextPacketSize() {
                Ok(n) => n,
                Err(_) => break,
            };
        }

        if last_send.elapsed() >= Duration::from_millis(20) {
            last_send = Instant::now();
            for i in 0..NFFT {
                let idx = (wr + i) & (NFFT - 1);
                re[i] = ring_l[idx] * hann[i];
                im[i] = ring_r[idx] * hann[i];
            }
            fft_radix2(re, im);

            for b in 0..NBANDS {
                let (mut pl, mut pr) = (0.0f32, 0.0f32);
                for k in b0[b]..=b1[b] {
                    let nk = NFFT - k;
                    let xr = 0.5 * (re[k] + re[nk]);
                    let xi = 0.5 * (im[k] - im[nk]);
                    let yr = 0.5 * (im[k] + im[nk]);
                    let yi = 0.5 * (re[nk] - re[k]);
                    let ml = xr * xr + xi * xi;
                    let mr = yr * yr + yi * yi;
                    if ml > pl {
                        pl = ml;
                    }
                    if mr > pr {
                        pr = mr;
                    }
                }
                let db_l = if pl > 1e-12 {
                    (10.0 * (pl * scale2).log10() + tilt[b]).clamp(-65.0, 0.0)
                } else {
                    -65.0
                };
                let db_r = if pr > 1e-12 {
                    (10.0 * (pr * scale2).log10() + tilt[b]).clamp(-65.0, 0.0)
                } else {
                    -65.0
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

fn best_session(mgr: &SmtcManager) -> Option<SmtcSession> {
    if let Ok(list) = mgr.GetSessions() {
        for i in 0..list.Size().unwrap_or(0) {
            if let Ok(s) = list.GetAt(i) {
                if let Ok(pb) = s.GetPlaybackInfo() {
                    if pb.PlaybackStatus().ok() == Some(PlaybackStatus::Playing) {
                        return Some(s);
                    }
                }
            }
        }
    }
    mgr.GetCurrentSession().ok()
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

fn handle_cmd(mgr: &SmtcManager, cmd: &str) {
    if let Some(sess) = best_session(mgr) {
        let c = cmd.trim();
        if let Some(ms_str) = c.strip_prefix('S') {
            if let Ok(ms) = ms_str.parse::<i64>() {
                let ticks = ms.max(0).saturating_mul(10_000);
                let _ = sess
                    .TryChangePlaybackPositionAsync(ticks)
                    .and_then(|op| op.get());
            }
            return;
        }
        match c {
            "p" => {
                let _ = sess.TryTogglePlayPauseAsync().and_then(|op| op.get());
            }
            "n" => {
                let _ = sess.TrySkipNextAsync().and_then(|op| op.get());
            }
            "b" => {
                let _ = sess.TrySkipPreviousAsync().and_then(|op| op.get());
            }
            _ => {}
        }
    }
}

fn signal_wake(wake: &Arc<(Mutex<bool>, Condvar)>) {
    let (lock, cv) = &**wake;
    *lock.lock().unwrap() = true;
    cv.notify_all();
}

fn main() {
    let mut host = std::env::var("K15_HOST").unwrap_or_default();
    let mut port: u16 = 15442;
    let mut fft_port: u16 = 15443;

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
            _ => i += 1,
        }
    }
    if host.is_empty() {
        return;
    }

    unsafe {
        let _ = CoInitializeEx(None, COINIT_MULTITHREADED);
    }

    let mgr = loop {
        match SmtcManager::RequestAsync().and_then(|op| op.get()) {
            Ok(m) => break m,
            Err(_) => thread::sleep(Duration::from_secs(2)),
        }
    };

    // Event-driven wakeup flag (0% idle CPU!)
    let wake = Arc::new((Mutex::new(true), Condvar::new()));
    {
        let w1 = wake.clone();
        let _ = mgr.CurrentSessionChanged(&TypedEventHandler::new(move |_, _| {
            signal_wake(&w1);
            Ok(())
        }));
        let w2 = wake.clone();
        let _ = mgr.SessionsChanged(&TypedEventHandler::new(move |_, _| {
            signal_wake(&w2);
            Ok(())
        }));
    }

    let fft = Arc::new(WasapiFft::new());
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
        let rx_mgr = mgr.clone();

        let reader_handle = stream.try_clone().ok().map(|rs| {
            thread::spawn(move || {
                let mut br = BufReader::new(rs);
                let mut line = String::new();
                while rx_alive.load(Ordering::Relaxed) {
                    line.clear();
                    match br.read_line(&mut line) {
                        Ok(0) | Err(_) => break,
                        Ok(_) => {
                            let s = line.trim();
                            if let Some(cmd) = s.strip_prefix("CMD ") {
                                handle_cmd(&rx_mgr, cmd);
                                signal_wake(&rx_wake);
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
                signal_wake(&rx_wake);
            })
        });

        let mut last_state = String::new();
        let mut last_meta_key = String::new();
        let mut last_track_key = String::new();
        let mut last_thumb_hash: u64 = 0;
        let mut track_changed_at = Instant::now();
        let mut cover_cleared = true;
        let mut last_pos_ms: i64 = -1;
        let mut last_pos_at = Instant::now();
        let mut last_ping = Instant::now();
        let mut hooked_app = String::new();
        let mut hooked_sess: Option<SmtcSession> = None;

        // Force initial sync on connect
        signal_wake(&wake);

        while alive.load(Ordering::Relaxed) {
            if let Some(sess) = best_session(&mgr) {
                let app_id = sess
                    .SourceAppUserModelId()
                    .map(|s| s.to_string_lossy())
                    .unwrap_or_default();
                if hooked_sess.is_none() || app_id != hooked_app {
                    let w1 = wake.clone();
                    let _ = sess.MediaPropertiesChanged(&TypedEventHandler::new(move |_, _| {
                        signal_wake(&w1);
                        Ok(())
                    }));
                    let w2 = wake.clone();
                    let _ = sess.PlaybackInfoChanged(&TypedEventHandler::new(move |_, _| {
                        signal_wake(&w2);
                        Ok(())
                    }));
                    let w3 = wake.clone();
                    let _ = sess.TimelinePropertiesChanged(&TypedEventHandler::new(move |_, _| {
                        signal_wake(&w3);
                        Ok(())
                    }));
                    hooked_app = app_id;
                    hooked_sess = Some(sess.clone());
                }

                let st_str = match sess.GetPlaybackInfo().and_then(|p| p.PlaybackStatus()) {
                    Ok(PlaybackStatus::Playing) => "playing",
                    Ok(PlaybackStatus::Paused) => "paused",
                    _ => "stopped",
                };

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
                                    pos_ms += delta;
                                    if dur_ms > 0 && pos_ms > dur_ms {
                                        pos_ms = dur_ms;
                                    }
                                }
                            }
                        }
                    }
                }

                if let Ok(props) = sess.TryGetMediaPropertiesAsync().and_then(|op| op.get()) {
                    let title = clean_field(&props.Title().map(|s| s.to_string_lossy()).unwrap_or_default());
                    let artist = clean_field(&props.Artist().map(|s| s.to_string_lossy()).unwrap_or_default());
                    let album = clean_field(&props.AlbumTitle().map(|s| s.to_string_lossy()).unwrap_or_default());

                    let track_key = format!("{}|{}|{}", title, artist, album);
                    let meta_key = format!("{}|{}", dur_ms, track_key);

                    let mut pos_jumped = false;
                    if last_pos_ms >= 0 {
                        if st_str == "playing" {
                            let expected = last_pos_ms + last_pos_at.elapsed().as_millis() as i64;
                            if (pos_ms - expected).abs() > 2500 {
                                pos_jumped = true;
                            }
                        } else if (pos_ms - last_pos_ms).abs() > 500 {
                            pos_jumped = true;
                        }
                    }

                    if meta_key != last_meta_key || pos_jumped || st_str != last_state {
                        let line = format!("META {}|{}|{}|{}|{}", dur_ms, pos_ms, title, artist, album);
                        if send_line(&mut stream, &line).is_err() {
                            break;
                        }
                        last_meta_key = meta_key;
                        last_pos_ms = pos_ms;
                        last_pos_at = Instant::now();
                    }

                    if st_str != last_state {
                        if send_line(&mut stream, &format!("STATE {}", st_str)).is_err() {
                            break;
                        }
                        last_state = st_str.to_string();
                    }

                    if track_key != last_track_key {
                        last_track_key = track_key;
                        track_changed_at = Instant::now();
                    }

                    // Always check thumbnail content hash so late-arriving Chrome/YouTube
                    // artwork updates immediately even after Title was already sent!
                    if !title.is_empty() {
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
                        } else if !cover_cleared && track_changed_at.elapsed() >= Duration::from_millis(1200) {
                            if send_line(&mut stream, "COVER 0").is_err() {
                                break;
                            }
                            last_thumb_hash = 0;
                            cover_cleared = true;
                        }
                    }
                }
            } else if last_state != "stopped" {
                if send_line(&mut stream, "STATE stopped").is_err() {
                    break;
                }
                last_state = "stopped".to_string();
                last_meta_key.clear();
                hooked_sess = None;
            }

            if last_ping.elapsed() >= Duration::from_secs(5) {
                if send_line(&mut stream, "PING").is_err() {
                    break;
                }
                last_ping = Instant::now();
            }

            // Sleep until an SMTC event arrives (0% CPU!) or 1.5 s fallback for seek/keepalive
            let (lock, cv) = &*wake;
            let mut dirty = lock.lock().unwrap();
            if !*dirty {
                let (guard, _) = cv.wait_timeout(dirty, Duration::from_millis(1500)).unwrap();
                dirty = guard;
            }
            *dirty = false;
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
