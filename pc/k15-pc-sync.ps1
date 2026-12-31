# Silent Windows SMTC -> FiiO K15 USB-mode Bridge
# Reads the active Windows media session (Spotify, Chrome/YouTube, TIDAL, Apple Music, VLC, etc.),
# streams track metadata & 240x240 album art over LAN to k15-spotbridge (TCP 15442) for:
#   - Front knob WS2812 RGB LED ambient sync (in USB DAC mode)
#   - Govee LAN ON-only room light sync (in USB DAC mode)
#   - Tap-to-open FiiO-native USB Now Playing display
#   - Bidirectional FiiO IR remote + touchscreen Play/Pause, Next, Previous control of your PC!
#
# Usage:
#   powershell -NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File .\k15-pc-sync.ps1 -K15Host 192.168.1.50

param(
    [string]$K15Host = $env:K15_HOST,
    [int]$Port = 15442,
    [int]$FftPort = 15443
)

if (-not $K15Host) {
    Write-Error "Provide -K15Host <K15_IP> or set `$env:K15_HOST"
    exit 1
}

$ErrorActionPreference = "SilentlyContinue"

Add-Type -AssemblyName System.Runtime.WindowsRuntime
Add-Type -AssemblyName System.Drawing

# WinRT async helpers for Windows PowerShell 5.1
$asTaskGeneric = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and
    $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncOperation`1'
})[0]

$asTaskAction = ([System.WindowsRuntimeSystemExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsTask' -and $_.GetParameters().Count -eq 1 -and
    $_.GetParameters()[0].ParameterType.Name -eq 'IAsyncAction'
})[0]

$asStream = ([System.IO.WindowsRuntimeStreamExtensions].GetMethods() | Where-Object {
    $_.Name -eq 'AsStream' -and $_.GetParameters().Count -eq 1 -and
    $_.GetParameters()[0].ParameterType.Name -eq 'IRandomAccessStream'
})[0]

function Await-WinRT($op, [Type]$resultType) {
    if ($null -eq $op) { return $null }
    $m = $asTaskGeneric.MakeGenericMethod($resultType)
    $t = $m.Invoke($null, @($op))
    if ($t.Wait(3000)) { return $t.Result }
    return $null
}

$mgrType   = [Windows.Media.Control.GlobalSystemMediaTransportControlsSessionManager, Windows.Media.Control, ContentType=WindowsRuntime]
$propsType = [Windows.Media.Control.GlobalSystemMediaTransportControlsSessionMediaProperties, Windows.Media.Control, ContentType=WindowsRuntime]
$streamType = [Windows.Storage.Streams.IRandomAccessStreamWithContentType, Windows.Storage.Streams, ContentType=WindowsRuntime]
$boolType  = [System.Boolean]

$jpegCodec = [System.Drawing.Imaging.ImageCodecInfo]::GetImageEncoders() | Where-Object { $_.MimeType -eq 'image/jpeg' } | Select-Object -First 1
$encParams = New-Object System.Drawing.Imaging.EncoderParameters(1)
$encParams.Param[0] = New-Object System.Drawing.Imaging.EncoderParameter([System.Drawing.Imaging.Encoder]::Quality, [long]82)

function Clean-Field([string]$s) {
    if (-not $s) { return "" }
    return ($s -replace '[\r\n|]+', ' ').Trim()
}

function Convert-ThumbToJpeg240($thumbRef) {
    if ($null -eq $thumbRef) { return $null }
    try {
        $winrtStream = Await-WinRT ($thumbRef.OpenReadAsync()) $streamType
        if ($null -eq $winrtStream) { return $null }
        $netStream = $asStream.Invoke($null, @($winrtStream))
        $msIn = New-Object System.IO.MemoryStream
        $netStream.CopyTo($msIn)
        $netStream.Dispose()
        $msIn.Position = 0

        $srcBmp = [System.Drawing.Image]::FromStream($msIn)
        # Center-crop to square so widescreen YouTube thumbnails look crisp as 240x240 album art
        $side = [Math]::Min($srcBmp.Width, $srcBmp.Height)
        $sx = [int](($srcBmp.Width - $side) / 2)
        $sy = [int](($srcBmp.Height - $side) / 2)

        $dstBmp = New-Object System.Drawing.Bitmap(240, 240, [System.Drawing.Imaging.PixelFormat]::Format24bppRgb)
        $g = [System.Drawing.Graphics]::FromImage($dstBmp)
        $g.InterpolationMode = [System.Drawing.Drawing2D.InterpolationMode]::HighQualityBicubic
        $g.DrawImage($srcBmp, (New-Object System.Drawing.Rectangle(0, 0, 240, 240)),
                     (New-Object System.Drawing.Rectangle($sx, $sy, $side, $side)),
                     [System.Drawing.GraphicsUnit]::Pixel)
        $g.Dispose()
        $srcBmp.Dispose()
        $msIn.Dispose()

        $msOut = New-Object System.IO.MemoryStream
        $dstBmp.Save($msOut, $jpegCodec, $encParams)
        $dstBmp.Dispose()
        $bytes = $msOut.ToArray()
        $msOut.Dispose()
        return $bytes
    } catch {
        return $null
    }
}

function Get-BestSession($mgr) {
    try {
        $sessions = $mgr.GetSessions()
        if ($sessions) {
            foreach ($s in $sessions) {
                $pb = $s.GetPlaybackInfo()
                if ($pb -and $pb.PlaybackStatus.ToString() -eq 'Playing') { return $s }
            }
        }
        return $mgr.GetCurrentSession()
    } catch {
        return $null
    }
}

function Send-Line($stream, [string]$line) {
    $bytes = [System.Text.Encoding]::UTF8.GetBytes($line + "`n")
    $stream.Write($bytes, 0, $bytes.Length)
}

function Handle-IncomingCmd($mgr, [string]$cmd) {
    $sess = Get-BestSession $mgr
    if ($null -eq $sess) { return }
    try {
        $c = $cmd.Trim()
        if ($c.StartsWith('S')) {
            [int64]$ms = 0
            if ([int64]::TryParse($c.Substring(1), [ref]$ms)) {
                if ($ms -lt 0) { $ms = 0 }
                [void](Await-WinRT ($sess.TryChangePlaybackPositionAsync($ms * 10000)) $boolType)
            }
            return
        }
        switch ($c) {
            'p' { [void](Await-WinRT ($sess.TryTogglePlayPauseAsync()) $boolType) }
            'n' { [void](Await-WinRT ($sess.TrySkipNextAsync()) $boolType) }
            'b' { [void](Await-WinRT ($sess.TrySkipPreviousAsync()) $boolType) }
        }
    } catch { }
}

# Pure built-in Windows WASAPI Loopback -> 50 fps Stereo 64-band FFT over UDP (0% CPU when stopped)
$wasapiCode = @'
using System;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Threading;

public class K15WasapiFft {
    [ComImport, Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")]
    private class MMDeviceEnumeratorCom {}

    [ComImport, Guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IMMDeviceEnumerator {
        [PreserveSig] int EnumAudioEndpoints(int dataFlow, int stateMask, out IntPtr devices);
        [PreserveSig] int GetDefaultAudioEndpoint(int dataFlow, int role, out IMMDevice endpoint);
    }

    [ComImport, Guid("D666063F-1587-4E43-81F1-B948E807363F"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IMMDevice {
        [PreserveSig] int Activate(ref Guid iid, int clsCtx, IntPtr activationParams, [MarshalAs(UnmanagedType.IUnknown)] out object iface);
    }

    [ComImport, Guid("1CB9AD4C-DBFA-4c32-B178-C2F568A703B2"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IAudioClient {
        [PreserveSig] int Initialize(int shareMode, int streamFlags, long hnsBufferDuration, long hnsPeriodicity, IntPtr pFormat, IntPtr audioSessionGuid);
        [PreserveSig] int GetBufferSize(out uint numBufferFrames);
        [PreserveSig] int GetStreamLatency(out long latency);
        [PreserveSig] int GetCurrentPadding(out uint numPaddingFrames);
        [PreserveSig] int IsFormatSupported(int shareMode, IntPtr pFormat, out IntPtr closestMatch);
        [PreserveSig] int GetMixFormat(out IntPtr ppDeviceFormat);
        [PreserveSig] int GetDevicePeriod(out long defaultPeriod, out long minPeriod);
        [PreserveSig] int Start();
        [PreserveSig] int Stop();
        [PreserveSig] int Reset();
        [PreserveSig] int SetEventHandle(IntPtr eventHandle);
        [PreserveSig] int GetService(ref Guid riid, [MarshalAs(UnmanagedType.IUnknown)] out object ppv);
    }

    [ComImport, Guid("C8ADBD64-E71E-48a0-A4DE-185C395CD317"), InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
    private interface IAudioCaptureClient {
        [PreserveSig] int GetBuffer(out IntPtr pData, out uint numFramesToRead, out uint flags, out ulong devicePosition, out ulong qpcPosition);
        [PreserveSig] int ReleaseBuffer(uint numFramesRead);
        [PreserveSig] int GetNextPacketSize(out uint numFramesInNextPacket);
    }

    [StructLayout(LayoutKind.Sequential, Pack = 1)]
    private struct WAVEFORMATEX {
        public ushort wFormatTag;
        public ushort nChannels;
        public uint nSamplesPerSec;
        public uint nAvgBytesPerSec;
        public ushort nBlockAlign;
        public ushort wBitsPerSample;
        public ushort cbSize;
    }

    private const int NFFT = 1024;
    private const int NBANDS = 64;
    private const uint MAGIC = 0x4B313553u;

    private volatile bool _running = false;
    private Thread _thread = null;
    private string _host;
    private int _port;

    public void Start(string host, int port) {
        if (_running) return;
        _host = host;
        _port = port;
        _running = true;
        _thread = new Thread(RunLoop);
        _thread.IsBackground = true;
        _thread.SetApartmentState(ApartmentState.MTA);
        _thread.Start();
    }

    public void Stop() {
        _running = false;
        var t = _thread;
        _thread = null;
        if (t != null && t.IsAlive) {
            try { t.Join(500); } catch {}
        }
    }

    private static void FftRadix2(float[] re, float[] im) {
        int n = re.Length;
        for (int i = 1, j = 0; i < n; i++) {
            int bit = n >> 1;
            for (; (j & bit) != 0; bit >>= 1) j ^= bit;
            j ^= bit;
            if (i < j) {
                float tr = re[i]; re[i] = re[j]; re[j] = tr;
                float ti = im[i]; im[i] = im[j]; im[j] = ti;
            }
        }
        for (int len = 2; len <= n; len <<= 1) {
            double ang = -2.0 * Math.PI / len;
            float wlr = (float)Math.Cos(ang), wli = (float)Math.Sin(ang);
            for (int i = 0; i < n; i += len) {
                float wr = 1.0f, wi = 0.0f;
                int half = len >> 1;
                for (int j = 0; j < half; j++) {
                    int u = i + j, v = u + half;
                    float tr = re[v] * wr - im[v] * wi;
                    float ti = re[v] * wi + im[v] * wr;
                    re[v] = re[u] - tr; im[v] = im[u] - ti;
                    re[u] += tr;      im[u] += ti;
                    float nwr = wr * wlr - wi * wli;
                    wi = wr * wli + wi * wlr;
                    wr = nwr;
                }
            }
        }
    }

    private void RunLoop() {
        float[] hann = new float[NFFT];
        for (int i = 0; i < NFFT; i++)
            hann[i] = 0.5f * (1.0f - (float)Math.Cos(2.0 * Math.PI * i / (NFFT - 1)));

        float[] ringL = new float[NFFT];
        float[] ringR = new float[NFFT];
        float[] re = new float[NFFT];
        float[] im = new float[NFFT];
        float[] bandsL = new float[NBANDS];
        float[] bandsR = new float[NBANDS];
        byte[] pkt = new byte[4 + NBANDS * 8];
        Buffer.BlockCopy(BitConverter.GetBytes(MAGIC), 0, pkt, 0, 4);

        while (_running) {
            IAudioClient client = null;
            IAudioCaptureClient capture = null;
            UdpClient udp = null;
            IntPtr pFmt = IntPtr.Zero;
            try {
                var enumerator = (IMMDeviceEnumerator)new MMDeviceEnumeratorCom();
                IMMDevice dev;
                if (enumerator.GetDefaultAudioEndpoint(0, 0, out dev) != 0 || dev == null) {
                    Thread.Sleep(300); continue;
                }
                Guid iidClient = new Guid("1CB9AD4C-DBFA-4c32-B178-C2F568A703B2");
                object oClient;
                if (dev.Activate(ref iidClient, 23, IntPtr.Zero, out oClient) != 0) {
                    Thread.Sleep(300); continue;
                }
                client = (IAudioClient)oClient;
                if (client.GetMixFormat(out pFmt) != 0 || pFmt == IntPtr.Zero) {
                    Thread.Sleep(300); continue;
                }
                var fmt = (WAVEFORMATEX)Marshal.PtrToStructure(pFmt, typeof(WAVEFORMATEX));
                int ch = fmt.nChannels > 0 ? fmt.nChannels : 2;
                int bps = fmt.wBitsPerSample;
                int sr = (int)(fmt.nSamplesPerSec > 0 ? fmt.nSamplesPerSec : 48000);
                bool isFloat = (fmt.wFormatTag == 3) || (fmt.wFormatTag == 0xFFFE && bps == 32);

                // AUDCLNT_SHAREMODE_SHARED = 0, AUDCLNT_STREAMFLAGS_LOOPBACK = 0x00020000
                if (client.Initialize(0, 0x00020000, 1000000, 0, pFmt, IntPtr.Zero) != 0) {
                    Thread.Sleep(300); continue;
                }
                Guid iidCap = new Guid("C8ADBD64-E71E-48a0-A4DE-185C395CD317");
                object oCap;
                if (client.GetService(ref iidCap, out oCap) != 0) {
                    Thread.Sleep(300); continue;
                }
                capture = (IAudioCaptureClient)oCap;
                if (client.Start() != 0) { Thread.Sleep(300); continue; }

                udp = new UdpClient();
                udp.Connect(_host, _port);

                // Precompute 64 log-spaced band edges (28 Hz .. 18 kHz) matching k15-vumeter
                int[] b0 = new int[NBANDS];
                int[] b1 = new int[NBANDS];
                float[] tilt = new float[NBANDS];
                double fMin = 28.0, fMax = Math.Min(18000.0, sr * 0.48);
                for (int b = 0; b < NBANDS; b++) {
                    double fLo = fMin * Math.Pow(fMax / fMin, (double)b / NBANDS);
                    double fHi = fMin * Math.Pow(fMax / fMin, (double)(b + 1) / NBANDS);
                    double fMid = Math.Sqrt(fLo * fHi);
                    int k0 = Math.Max(1, (int)Math.Floor(fLo * NFFT / sr));
                    int k1 = Math.Min(NFFT / 2 - 1, Math.Max(k0, (int)Math.Ceiling(fHi * NFFT / sr)));
                    b0[b] = k0; b1[b] = k1;
                    tilt[b] = (fMid > 180.0) ? (float)(2.8 * Math.Log(fMid / 180.0) / Math.Log(2.0)) : 0.0f;
                }

                int wr = 0;
                long lastSend = Environment.TickCount;
                byte[] raw = new byte[65536];

                while (_running) {
                    uint nextPkt = 0;
                    if (capture.GetNextPacketSize(out nextPkt) != 0) break;
                    while (nextPkt > 0 && _running) {
                        IntPtr pData;
                        uint frames, flags;
                        ulong dpos, qpc;
                        if (capture.GetBuffer(out pData, out frames, out flags, out dpos, out qpc) != 0) break;
                        int bytes = (int)(frames * fmt.nBlockAlign);
                        if ((flags & 2) != 0) {
                            // AUDCLNT_BUFFERFLAGS_SILENT
                            for (uint f = 0; f < frames; f++) {
                                ringL[wr] = 0f; ringR[wr] = 0f;
                                wr = (wr + 1) & (NFFT - 1);
                            }
                        } else if (bytes > 0) {
                            if (bytes > raw.Length) raw = new byte[bytes];
                            Marshal.Copy(pData, raw, 0, bytes);
                            int stride = fmt.nBlockAlign;
                            for (uint f = 0; f < frames; f++) {
                                int off = (int)(f * stride);
                                float sl = 0f, srSample = 0f;
                                if (isFloat && bps == 32) {
                                    sl = BitConverter.ToSingle(raw, off);
                                    srSample = (ch > 1) ? BitConverter.ToSingle(raw, off + 4) : sl;
                                } else if (bps == 16) {
                                    sl = BitConverter.ToInt16(raw, off) / 32768.0f;
                                    srSample = (ch > 1) ? BitConverter.ToInt16(raw, off + 2) / 32768.0f : sl;
                                }
                                ringL[wr] = sl; ringR[wr] = srSample;
                                wr = (wr + 1) & (NFFT - 1);
                            }
                        }
                        capture.ReleaseBuffer(frames);
                        if (capture.GetNextPacketSize(out nextPkt) != 0) break;
                    }

                    long now = Environment.TickCount;
                    if ((now - lastSend) >= 20) {
                        lastSend = now;
                        for (int i = 0; i < NFFT; i++) {
                            int idx = (wr + i) & (NFFT - 1);
                            re[i] = ringL[idx] * hann[i];
                            im[i] = ringR[idx] * hann[i];
                        }
                        FftRadix2(re, im);

                        const float scale = 1.0f / (NFFT * 0.25f);
                        for (int b = 0; b < NBANDS; b++) {
                            float pL = 0f, pR = 0f;
                            for (int k = b0[b]; k <= b1[b]; k++) {
                                int nk = NFFT - k;
                                float xr = 0.5f * (re[k] + re[nk]);
                                float xi = 0.5f * (im[k] - im[nk]);
                                float yr = 0.5f * (im[k] + im[nk]);
                                float yi = 0.5f * (re[nk] - re[k]);
                                float mL = xr * xr + xi * xi;
                                float mR = yr * yr + yi * yi;
                                if (mL > pL) pL = mL;
                                if (mR > pR) pR = mR;
                            }
                            float dbL = (pL > 1e-12f) ? (10.0f * (float)Math.Log10(pL * scale * scale) + tilt[b]) : -80.0f;
                            float dbR = (pR > 1e-12f) ? (10.0f * (float)Math.Log10(pR * scale * scale) + tilt[b]) : -80.0f;
                            bandsL[b] = dbL < -65f ? -65f : (dbL > 0f ? 0f : dbL);
                            bandsR[b] = dbR < -65f ? -65f : (dbR > 0f ? 0f : dbR);
                        }
                        Buffer.BlockCopy(bandsL, 0, pkt, 4, NBANDS * 4);
                        Buffer.BlockCopy(bandsR, 0, pkt, 4 + NBANDS * 4, NBANDS * 4);
                        try { udp.Send(pkt, pkt.Length); } catch {}
                    }
                    Thread.Sleep(6);
                }
            } catch {
                Thread.Sleep(300);
            } finally {
                if (client != null) { try { client.Stop(); } catch {} }
                if (pFmt != IntPtr.Zero) Marshal.FreeCoTaskMem(pFmt);
                if (udp != null) { try { udp.Close(); } catch {} }
            }
        }
    }
}
'@
Add-Type -TypeDefinition $wasapiCode -Language CSharp
$fftStreamer = New-Object K15WasapiFft

$mgr = Await-WinRT ($mgrType::RequestAsync()) $mgrType
if ($null -eq $mgr) { exit 1 }

while ($true) {
    $client = $null
    $stream = $null
    try {
        $client = New-Object System.Net.Sockets.TcpClient
        $ar = $client.BeginConnect($K15Host, $Port, $null, $null)
        if (-not $ar.AsyncWaitHandle.WaitOne(3000, $false) -or -not $client.Connected) {
            $client.Close()
            Start-Sleep -Seconds 3
            continue
        }
        $client.EndConnect($ar)
        $client.NoDelay = $true
        $stream = $client.GetStream()

        $lastState = ""
        $lastMetaKey = ""
        $lastTrackKey = ""
        $lastPosSentMs = -1
        $lastPosTick = [DateTime]::UtcNow
        $lastPing = [DateTime]::UtcNow
        $rxBuf = ""
        $readArr = New-Object byte[] 512

        while ($client.Connected) {
            # 1. Drain any incoming K15 IR remote / touchscreen commands (non-blocking)
            while ($stream.DataAvailable) {
                $n = $stream.Read($readArr, 0, $readArr.Length)
                if ($n -le 0) { throw "disconnected" }
                $rxBuf += [System.Text.Encoding]::UTF8.GetString($readArr, 0, $n)
                if ($rxBuf.Length -gt 2048) { $rxBuf = "" }
                while ($rxBuf.Contains("`n")) {
                    $idx = $rxBuf.IndexOf("`n")
                    $line = $rxBuf.Substring(0, $idx).Trim()
                    $rxBuf = $rxBuf.Substring($idx + 1)
                    if ($line.StartsWith("CMD ")) {
                        Handle-IncomingCmd $mgr $line.Substring(4)
                    } elseif ($line -eq "FFT 1") {
                        $fftStreamer.Start($K15Host, $FftPort)
                    } elseif ($line -eq "FFT 0") {
                        $fftStreamer.Stop()
                    }
                }
            }

            # 2. Poll active Windows SMTC media session
            $sess = Get-BestSession $mgr
            $now = [DateTime]::UtcNow
            if ($null -eq $sess) {
                if ($lastState -ne "stopped") {
                    Send-Line $stream "STATE stopped"
                    $lastState = "stopped"
                    $lastMetaKey = ""
                }
            } else {
                $pb = $sess.GetPlaybackInfo()
                $stStr = "stopped"
                if ($pb) {
                    $psName = $pb.PlaybackStatus.ToString()
                    if ($psName -eq 'Playing')     { $stStr = "playing" }
                    elseif ($psName -eq 'Paused')  { $stStr = "paused" }
                }

                $props = Await-WinRT ($sess.TryGetMediaPropertiesAsync()) $propsType
                $tl = $sess.GetTimelineProperties()
                $durMs = 0
                $posMs = 0
                if ($tl) {
                    $durMs = [int][Math]::Max(0, $tl.EndTime.TotalMilliseconds)
                    $posMs = [int][Math]::Max(0, $tl.Position.TotalMilliseconds)
                    # SMTC Position is frozen at LastUpdatedTime; advance while playing
                    if ($stStr -eq "playing" -and $tl.LastUpdatedTime.Year -gt 2000) {
                        $delta = ($now - $tl.LastUpdatedTime.UtcDateTime).TotalMilliseconds
                        if ($delta -gt 0 -and $delta -lt 3600000) {
                            $posMs = [int]($posMs + $delta)
                            if ($durMs -gt 0 -and $posMs -gt $durMs) { $posMs = $durMs }
                        }
                    }
                }

                $title  = Clean-Field ($props.Title)
                $artist = Clean-Field ($props.Artist)
                $album  = Clean-Field ($props.AlbumTitle)
                $trackKey = "$title|$artist|$album"
                $metaKey  = "$durMs|$trackKey"

                # Detect manual seeks (> 2.5s drift from expected running position)
                $posJumped = $false
                if ($lastPosSentMs -ge 0 -and $stStr -eq "playing") {
                    $expected = $lastPosSentMs + ($now - $lastPosTick).TotalMilliseconds
                    if ([Math]::Abs($posMs - $expected) -gt 2500) { $posJumped = $true }
                }

                if ($metaKey -ne $lastMetaKey -or $posJumped -or ($stStr -ne $lastState)) {
                    Send-Line $stream "META $durMs|$posMs|$title|$artist|$album"
                    $lastMetaKey = $metaKey
                    $lastPosSentMs = $posMs
                    $lastPosTick = $now
                }

                if ($stStr -ne $lastState) {
                    Send-Line $stream "STATE $stStr"
                    $lastState = $stStr
                }

                if ($trackKey -ne $lastTrackKey -and $title -ne "") {
                    $lastTrackKey = $trackKey
                    $jpg = Convert-ThumbToJpeg240 $props.Thumbnail
                    if ($jpg -and $jpg.Length -gt 0 -and $jpg.Length -le 262144) {
                        Send-Line $stream "COVER $($jpg.Length)"
                        $stream.Write($jpg, 0, $jpg.Length)
                    } else {
                        Send-Line $stream "COVER 0"
                    }
                }
            }

            # 3. Keepalive every 5 seconds
            if (($now - $lastPing).TotalSeconds -ge 5) {
                Send-Line $stream "PING"
                $lastPing = $now
            }

            Start-Sleep -Milliseconds 350
        }
    } catch {
        # Reconnect cleanly after brief backoff
    } finally {
        try { $fftStreamer.Stop() } catch {}
        if ($stream) { try { $stream.Dispose() } catch {} }
        if ($client) { try { $client.Close() } catch {} }
    }
    Start-Sleep -Seconds 3
}
