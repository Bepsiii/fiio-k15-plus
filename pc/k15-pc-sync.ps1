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
    [int]$Port = 15442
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
        switch ($cmd.Trim()) {
            'p' { [void](Await-WinRT ($sess.TryTogglePlayPauseAsync()) $boolType) }
            'n' { [void](Await-WinRT ($sess.TrySkipNextAsync()) $boolType) }
            'b' { [void](Await-WinRT ($sess.TrySkipPreviousAsync()) $boolType) }
        }
    } catch { }
}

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
                while ($rxBuf.Contains("`n")) {
                    $idx = $rxBuf.IndexOf("`n")
                    $line = $rxBuf.Substring(0, $idx).Trim()
                    $rxBuf = $rxBuf.Substring($idx + 1)
                    if ($line.StartsWith("CMD ")) {
                        Handle-IncomingCmd $mgr $line.Substring(4)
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
        if ($stream) { try { $stream.Dispose() } catch {} }
        if ($client) { try { $client.Close() } catch {} }
    }
    Start-Sleep -Seconds 3
}
