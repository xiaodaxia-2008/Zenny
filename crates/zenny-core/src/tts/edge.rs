//! Edge TTS WebSocket client, ported from `src/core/edge_tts.cpp`.
//!
//! Connects directly or through an `HTTPS_PROXY` HTTP CONNECT tunnel (the only
//! proxy kind the C++ version supports), speaks the Edge read-aloud protocol
//! and returns MP3 audio. MP3 is decoded to 24 kHz mono PCM with Symphonia.

use std::ops::Range;
use std::time::{SystemTime, UNIX_EPOCH};

use tokio::io::{AsyncReadExt, AsyncWriteExt};
use tokio::net::TcpStream;
use tokio_tungstenite::tungstenite::Message;
use tokio_tungstenite::tungstenite::client::IntoClientRequest;
use tokio_tungstenite::tungstenite::http::HeaderValue;

use futures_util::{SinkExt, StreamExt};

use super::gec::sec_ms_gec;

const HOST: &str = "speech.platform.bing.com";
const TRUSTED_CLIENT_TOKEN: &str = "6A5AA1D4EAFF4E9FB37E23D68491D6F4";
const USER_AGENT: &str = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/143.0.0.0 \
                          Safari/537.36 Edg/143.0.0.0";
const MAX_AUDIO_BYTES: usize = 16 * 1024 * 1024;
const MAX_PCM_FRAMES: usize = 24_000 * 600;

/// Splits text into the 3000-byte requests Edge accepts, never cutting a
/// UTF-8 sequence in half.
pub fn split_text(text: &str) -> Result<Vec<Range<usize>>, String> {
    if text.is_empty() || text.len() > 100_000 {
        return Err("Edge TTS text must contain 1..100000 UTF-8 bytes".to_owned());
    }
    let mut ranges = Vec::new();
    let mut position = 0;
    while position < text.len() {
        let mut end = (position + 3000).min(text.len());
        while end < text.len() && !text.is_char_boundary(end) {
            end -= 1;
        }
        if end == position {
            return Err("invalid UTF-8 text".to_owned());
        }
        ranges.push(position..end);
        position = end;
    }
    Ok(ranges)
}

/// Synthesizes the whole text and returns the concatenated MP3 chunks.
pub async fn synthesize(text: &str, voice: &str, speed: f64) -> Result<Vec<u8>, String> {
    let mut audio = Vec::new();
    for chunk in synthesize_chunks(text, voice, speed).await? {
        audio.extend_from_slice(&chunk);
    }
    Ok(audio)
}

/// Synthesizes each 3000-byte chunk separately (one WebSocket per chunk).
pub async fn synthesize_chunks(
    text: &str,
    voice: &str,
    speed: f64,
) -> Result<Vec<Vec<u8>>, String> {
    let timestamp = now_seconds();
    let mut chunks = Vec::new();
    for range in split_text(text)? {
        chunks.push(synthesize_at(&text[range], voice, speed, timestamp, true).await?);
    }
    Ok(chunks)
}

/// Synthesizes and decodes to 24 kHz mono 16-bit little-endian PCM.
pub async fn synthesize_pcm(text: &str, voice: &str, speed: f64) -> Result<Vec<u8>, String> {
    decode_edge_audio(&synthesize_chunks(text, voice, speed).await?)
}

/// Decodes Edge MP3 chunks to 24 kHz mono 16-bit little-endian PCM.
pub fn decode_edge_audio(chunks: &[Vec<u8>]) -> Result<Vec<u8>, String> {
    if chunks.is_empty() {
        return Err("Edge TTS returned no audio".to_owned());
    }
    let mut samples = 0usize;
    let mut pcm = Vec::new();
    for chunk in chunks {
        let decoded = crate::audio::mp3::decode_mp3_to_pcm16(chunk, 24_000)
            .map_err(|error| format!("Edge TTS audio decode failed: {error}"))?;
        if decoded.len() > MAX_PCM_FRAMES - samples {
            return Err("Edge TTS audio exceeds 10 minutes".to_owned());
        }
        samples += decoded.len();
        pcm.extend_from_slice(&crate::audio::pcm16_le(&decoded));
    }
    Ok(pcm)
}

async fn synthesize_at(
    text: &str,
    voice: &str,
    speed: f64,
    timestamp: i64,
    retry: bool,
) -> Result<Vec<u8>, String> {
    if text.is_empty()
        || text.len() > 4000
        || voice.is_empty()
        || voice.len() > 128
        || !speed.is_finite()
        || !(0.25..=4.0).contains(&speed)
    {
        return Err(
            "Edge TTS requires text of 1..4000 UTF-8 bytes, a voice, and speed 0.25..4".to_owned(),
        );
    }
    let mut timestamp = timestamp;
    let mut retry = retry;
    let mut socket = loop {
        let tls = connect_tls().await?;
        let target = format!(
            "/consumer/speech/synthesize/readaloud/edge/v1?TrustedClientToken={TRUSTED_CLIENT_TOKEN}&ConnectionId={}&Sec-MS-GEC={}&Sec-MS-GEC-Version=2-143.0.3650.75",
            nonce()?,
            sec_ms_gec(timestamp)
        );
        let mut request = format!("wss://{HOST}{target}")
            .into_client_request()
            .map_err(|error| error.to_string())?;
        {
            let headers = request.headers_mut();
            headers.insert("User-Agent", HeaderValue::from_static(USER_AGENT));
            headers.insert(
                "Origin",
                HeaderValue::from_static("chrome-extension://jdiccldimpdaibmpdkjnbmckianbfold"),
            );
            headers.insert(
                "Cookie",
                HeaderValue::from_str(&format!("muid={};", nonce()?))
                    .map_err(|error| error.to_string())?,
            );
            headers.insert(
                "Accept-Language",
                HeaderValue::from_static("en-US,en;q=0.9"),
            );
            headers.insert("Pragma", HeaderValue::from_static("no-cache"));
            headers.insert("Cache-Control", HeaderValue::from_static("no-cache"));
        }
        match tokio_tungstenite::client_async(request, tls).await {
            Ok((socket, _response)) => break socket,
            Err(tokio_tungstenite::tungstenite::Error::Http(response))
                if retry && response.status() == 403 =>
            {
                retry = false;
                let server_time = response
                    .headers()
                    .get("date")
                    .and_then(|value| value.to_str().ok())
                    .and_then(|date| httpdate::parse_http_date(date).ok())
                    .and_then(|date| date.duration_since(UNIX_EPOCH).ok())
                    .map(|duration| duration.as_secs() as i64);
                if let Some(server_time) = server_time {
                    timestamp = server_time;
                    continue;
                }
                return Err("Edge TTS websocket handshake failed: HTTP 403".to_owned());
            }
            Err(error) => {
                return Err(format!("Edge TTS websocket handshake failed: {error}"));
            }
        }
    };

    let config = "Content-Type:application/json; charset=utf-8\r\nPath:speech.config\r\n\r\n\
                  {\"context\":{\"synthesis\":{\"audio\":{\"metadataoptions\":{\
                  \"sentenceBoundaryEnabled\":\"false\",\"wordBoundaryEnabled\":\"false\"},\
                  \"outputFormat\":\"audio-24khz-48kbitrate-mono-mp3\"}}}}";
    socket
        .send(Message::Text(config.into()))
        .await
        .map_err(|error| error.to_string())?;
    let ssml = build_ssml(text, voice, speed);
    let message = format!(
        "X-RequestId:{}\r\nContent-Type:application/ssml+xml\r\nPath:ssml\r\n\r\n{ssml}",
        nonce()?
    );
    socket
        .send(Message::Text(message.into()))
        .await
        .map_err(|error| error.to_string())?;

    let mut audio = Vec::new();
    loop {
        let Some(message) = socket.next().await else {
            break;
        };
        let message = message.map_err(|error| error.to_string())?;
        match message {
            Message::Text(text) => {
                if text.as_str().contains("Path:turn.end") {
                    break;
                }
            }
            Message::Binary(bytes) => {
                if bytes.len() >= 2 {
                    let header = (usize::from(bytes[0]) << 8) | usize::from(bytes[1]);
                    if header + 2 <= bytes.len()
                        && bytes[2..2 + header]
                            .windows(b"Path:audio".len())
                            .any(|window| window == b"Path:audio")
                    {
                        audio.extend_from_slice(&bytes[2 + header..]);
                    }
                }
                if audio.len() > MAX_AUDIO_BYTES {
                    return Err("Edge TTS audio exceeds limit".to_owned());
                }
            }
            Message::Close(_) => break,
            _ => {}
        }
    }
    if audio.is_empty() {
        return Err("Edge TTS returned no audio".to_owned());
    }
    Ok(audio)
}

fn build_ssml(text: &str, voice: &str, speed: f64) -> String {
    let rate = (((speed - 1.0) * 100.0) as i32).clamp(-50, 300);
    let sign = if rate >= 0 { "+" } else { "" };
    format!(
        "<speak version='1.0' xmlns='http://www.w3.org/2001/10/synthesis' xml:lang='en-US'>\
         <voice name='{}'><prosody pitch='+0Hz' rate='{sign}{rate}%' volume='+0%'>{}</prosody>\
         </voice></speak>",
        escape_xml(voice),
        escape_xml(text)
    )
}

/// XML-escapes the five special characters and replaces control characters.
fn escape_xml(text: &str) -> String {
    let mut output = String::with_capacity(text.len());
    for character in text.chars() {
        match character {
            '&' => output.push_str("&amp;"),
            '<' => output.push_str("&lt;"),
            '>' => output.push_str("&gt;"),
            '"' => output.push_str("&quot;"),
            '\'' => output.push_str("&apos;"),
            c if (c as u32) < 32 && c != '\t' && c != '\n' && c != '\r' => output.push(' '),
            c => output.push(c),
        }
    }
    output
}

/// Connects to the Edge host directly or through an HTTP CONNECT proxy, then
/// upgrades to TLS.
async fn connect_tls() -> Result<tokio_native_tls::TlsStream<TcpStream>, String> {
    let proxy = std::env::var("HTTPS_PROXY")
        .ok()
        .filter(|value| !value.is_empty())
        .or_else(|| {
            std::env::var("https_proxy")
                .ok()
                .filter(|value| !value.is_empty())
        });
    let tcp = if let Some(proxy) = proxy {
        let proxy = proxy
            .strip_prefix("http://")
            .ok_or_else(|| "Edge TTS supports HTTP CONNECT proxies only".to_owned())?;
        if proxy.contains('@') {
            return Err("authenticated Edge TTS proxies are not supported".to_owned());
        }
        let (host, port) = match proxy.rfind(':') {
            Some(colon) => (&proxy[..colon], &proxy[colon + 1..]),
            None => (proxy, "80"),
        };
        let mut stream = TcpStream::connect(format!("{host}:{port}"))
            .await
            .map_err(|error| error.to_string())?;
        let connect = format!("CONNECT {HOST}:443 HTTP/1.1\r\nHost: {HOST}:443\r\n\r\n");
        stream
            .write_all(connect.as_bytes())
            .await
            .map_err(|error| error.to_string())?;
        let mut header = Vec::new();
        let mut byte = [0u8; 1];
        while !header.ends_with(b"\r\n\r\n") {
            if header.len() > 64 * 1024 {
                return Err("Edge TTS proxy response is too large".to_owned());
            }
            let read = stream
                .read(&mut byte)
                .await
                .map_err(|error| error.to_string())?;
            if read == 0 {
                return Err("Edge TTS proxy closed the connection".to_owned());
            }
            header.push(byte[0]);
        }
        let text = String::from_utf8_lossy(&header);
        let status = text
            .lines()
            .next()
            .and_then(|line| line.split_whitespace().nth(1))
            .unwrap_or_default();
        if status != "200" {
            return Err(format!("Edge TTS proxy CONNECT failed: HTTP {status}"));
        }
        stream
    } else {
        TcpStream::connect((HOST, 443))
            .await
            .map_err(|error| error.to_string())?
    };
    let connector = native_tls::TlsConnector::new().map_err(|error| error.to_string())?;
    tokio_native_tls::TlsConnector::from(connector)
        .connect(HOST, tcp)
        .await
        .map_err(|error| format!("TLS handshake failed: {error}"))
}

fn now_seconds() -> i64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|duration| duration.as_secs() as i64)
        .unwrap_or_default()
}

fn nonce() -> Result<String, String> {
    let mut bytes = [0u8; 16];
    getrandom::fill(&mut bytes)
        .map_err(|error| format!("secure random generation failed: {error}"))?;
    Ok(bytes.iter().map(|byte| format!("{byte:02X}")).collect())
}

#[cfg(test)]
mod tests {
    use super::{build_ssml, escape_xml, split_text};

    #[test]
    fn escapes_xml_specials() {
        assert_eq!(escape_xml("a<b>&'\"\u{1}"), "a&lt;b&gt;&amp;&apos;&quot; ");
    }

    #[test]
    fn builds_ssml_with_clamped_rate() {
        let ssml = build_ssml("hello", "en-US-AriaNeural", 1.5);
        assert!(ssml.contains("rate='+50%'"));
        assert!(ssml.contains("voice name='en-US-AriaNeural'"));
        let fast = build_ssml("hello", "v", 10.0);
        assert!(fast.contains("rate='+300%'"));
        let slow = build_ssml("hello", "v", 0.1);
        assert!(slow.contains("rate='-50%'"));
    }

    #[test]
    fn splits_text_on_utf8_boundaries() {
        let text = "中".repeat(2000); // 6000 bytes
        let ranges = split_text(&text).unwrap();
        assert_eq!(ranges.len(), 2);
        assert_eq!(ranges[0], 0..3000);
        assert_eq!(ranges[1], 3000..6000);
        assert!(ranges.iter().all(|range| text.is_char_boundary(range.end)));
        assert_eq!(
            split_text("").unwrap_err(),
            "Edge TTS text must contain 1..100000 UTF-8 bytes"
        );
    }
}
