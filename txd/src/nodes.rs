//! Tabela de "dispositivos". Cada linha vira um arquivo em $ROOT e chama os
//! comandos termux-* que ja existem (a ponte com o Android continua a mesma).
use std::path::Path;
use std::sync::Arc;
use std::thread;
use std::time::Duration;

use crate::control::VERSION;
use crate::fifo;
use crate::json;
use crate::log;
use crate::runner;
use crate::store::Store;
use crate::util;

pub struct Counts {
    pub lazy: usize,
    pub sinks: usize,
}

fn argv(a: &[&str]) -> Vec<String> {
    let mut v: Vec<String> = a.iter().map(|s| s.to_string()).collect();
    if let Some(first) = v.first().cloned() {
        if !first.starts_with('/') {
            v[0] = util::bin(&first);
        }
    }
    v
}

fn secs(n: u64) -> Duration {
    Duration::from_secs(n)
}

// ------------------------------------------------------------------ leitura sob demanda

struct Lazy {
    path: &'static str,
    argv: &'static [&'static str],
    timeout: u64,
    key: Option<&'static str>,
}

const LOC: &[&str] = &["termux-location", "-p", "network", "-r", "once"];

const LAZY: &[Lazy] = &[
    Lazy { path: "clipboard/get", argv: &["termux-clipboard-get"], timeout: 10, key: None },
    Lazy { path: "location/json", argv: LOC, timeout: 60, key: None },
    Lazy { path: "location/latitude", argv: LOC, timeout: 60, key: Some("latitude") },
    Lazy { path: "location/longitude", argv: LOC, timeout: 60, key: Some("longitude") },
    Lazy { path: "location/altitude", argv: LOC, timeout: 60, key: Some("altitude") },
    Lazy { path: "location/accuracy", argv: LOC, timeout: 60, key: Some("accuracy") },
    Lazy { path: "telephony/deviceinfo", argv: &["termux-telephony-deviceinfo"], timeout: 15, key: None },
    Lazy { path: "telephony/cellinfo", argv: &["termux-telephony-cellinfo"], timeout: 20, key: None },
    Lazy { path: "audio/volume_json", argv: &["termux-volume"], timeout: 10, key: None },
    Lazy { path: "contacts/list", argv: &["termux-contact-list"], timeout: 30, key: None },
    Lazy { path: "sms/inbox", argv: &["termux-sms-list", "-l", "30"], timeout: 30, key: None },
    Lazy { path: "calllog", argv: &["termux-call-log", "-l", "30"], timeout: 30, key: None },
    Lazy { path: "notify/list", argv: &["termux-notification-list"], timeout: 15, key: None },
    Lazy { path: "camera/info", argv: &["termux-camera-info"], timeout: 15, key: None },
    Lazy { path: "net/wifi/scan", argv: &["termux-wifi-scaninfo"], timeout: 30, key: None },
    Lazy { path: "tts/engines", argv: &["termux-tts-engines"], timeout: 15, key: None },
    Lazy { path: "usb/list", argv: &["termux-usb", "-l"], timeout: 15, key: None },
    Lazy { path: "media/info", argv: &["termux-media-player", "info"], timeout: 10, key: None },
    Lazy { path: "infrared/frequencies", argv: &["termux-infrared-frequencies"], timeout: 15, key: None },
    Lazy { path: "sensors/list", argv: &["termux-sensor", "-l"], timeout: 20, key: None },
];

fn produce(cmd: &[String], timeout: u64, key: Option<&'static str>) -> String {
    let mut out = match runner::run(cmd, None, secs(timeout)) {
        Ok(o) => match key {
            Some(k) => json::get(&o, k).unwrap_or_default(),
            None => o,
        },
        Err(e) => {
            log::info(&format!("{}: {}", cmd.join(" "), e));
            format!("erro: {}", e)
        }
    };
    if !out.ends_with('\n') {
        out.push('\n');
    }
    out
}

// ------------------------------------------------------------------ escrita (acoes)

struct Job {
    argv: Vec<String>,
    stdin: Option<String>,
}

struct Sink {
    path: &'static str,
    help: &'static str,
    build: fn(&str) -> Option<Job>,
    timeout: u64,
}

const SINKS: &[Sink] = &[
    Sink { path: "vibrator/vibrate", help: "duracao em ms (ex: 300)", build: b_vibrate, timeout: 10 },
    Sink { path: "notify/toast", help: "texto do toast", build: b_toast, timeout: 10 },
    Sink { path: "notify/post", help: "1a linha = titulo, o resto = conteudo", build: b_notify, timeout: 15 },
    Sink { path: "tts/speak", help: "texto a ser falado", build: b_tts, timeout: 120 },
    Sink { path: "clipboard/set", help: "texto para a area de transferencia", build: b_clip_set, timeout: 10 },
    Sink { path: "sms/send", help: "NUMERO mensagem...", build: b_sms, timeout: 20 },
    Sink { path: "call/dial", help: "numero a discar", build: b_call, timeout: 15 },
    Sink { path: "net/wifi/enable", help: "1 ou 0", build: b_wifi, timeout: 15 },
    Sink { path: "camera/photo", help: "arquivo.jpg de saida (camera traseira)", build: b_photo_back, timeout: 40 },
    Sink { path: "camera/photo_front", help: "arquivo.jpg de saida (camera frontal)", build: b_photo_front, timeout: 40 },
    Sink { path: "media/play", help: "arquivo de audio para tocar", build: b_play, timeout: 15 },
    Sink { path: "media/control", help: "pause | stop | resume", build: b_media_ctl, timeout: 10 },
    Sink { path: "mic/record", help: "start | stop", build: b_mic, timeout: 15 },
    Sink { path: "wallpaper/set", help: "arquivo de imagem", build: b_wallpaper, timeout: 20 },
    Sink { path: "share/file", help: "arquivo para compartilhar", build: b_share, timeout: 20 },
    Sink { path: "download/url", help: "URL http(s) para baixar", build: b_download, timeout: 20 },
];

fn simple(a: &[&str]) -> Option<Job> {
    Some(Job { argv: argv(a), stdin: None })
}

fn b_vibrate(s: &str) -> Option<Job> {
    let ms: u32 = s.trim().parse().ok()?;
    let ms = ms.clamp(1, 10_000).to_string();
    simple(&["termux-vibrate", "-d", ms.as_str(), "-f"])
}

fn b_toast(s: &str) -> Option<Job> {
    let t = s.trim();
    if t.is_empty() {
        return None;
    }
    simple(&["termux-toast", t])
}

fn b_notify(s: &str) -> Option<Job> {
    let mut parts = s.trim().splitn(2, '\n');
    let title = parts.next()?.trim();
    if title.is_empty() {
        return None;
    }
    let content = parts
        .next()
        .map(|c| c.trim())
        .filter(|c| !c.is_empty())
        .unwrap_or(title);
    simple(&["termux-notification", "--title", title, "--content", content])
}

fn b_tts(s: &str) -> Option<Job> {
    let t = s.trim();
    if t.is_empty() {
        return None;
    }
    simple(&["termux-tts-speak", t])
}

fn b_clip_set(s: &str) -> Option<Job> {
    let t = s.strip_suffix('\n').unwrap_or(s);
    Some(Job {
        argv: argv(&["termux-clipboard-set"]),
        stdin: Some(t.to_string()),
    })
}

fn b_sms(s: &str) -> Option<Job> {
    let (num, msg) = s.trim().split_once(char::is_whitespace)?;
    let msg = msg.trim();
    if msg.is_empty() || !num.chars().all(|c| c.is_ascii_digit() || matches!(c, '+' | '-' | ',')) {
        return None;
    }
    simple(&["termux-sms-send", "-n", num, msg])
}

fn b_call(s: &str) -> Option<Job> {
    let n = s.trim();
    if n.is_empty() || !n.chars().all(|c| c.is_ascii_digit() || matches!(c, '+' | '*' | '#' | '-')) {
        return None;
    }
    simple(&["termux-telephony-call", n])
}

fn b_wifi(s: &str) -> Option<Job> {
    let v = match s.trim().to_lowercase().as_str() {
        "1" | "true" | "on" => "true",
        "0" | "false" | "off" => "false",
        _ => return None,
    };
    simple(&["termux-wifi-enable", v])
}

fn photo(s: &str, cam: &str) -> Option<Job> {
    let p = s.trim();
    if p.is_empty() {
        return None;
    }
    simple(&["termux-camera-photo", "-c", cam, p])
}

fn b_photo_back(s: &str) -> Option<Job> {
    photo(s, "0")
}

fn b_photo_front(s: &str) -> Option<Job> {
    photo(s, "1")
}

fn b_play(s: &str) -> Option<Job> {
    let p = s.trim();
    if p.is_empty() {
        return None;
    }
    simple(&["termux-media-player", "play", p])
}

fn b_media_ctl(s: &str) -> Option<Job> {
    match s.trim().to_lowercase().as_str() {
        "pause" => simple(&["termux-media-player", "pause"]),
        "stop" => simple(&["termux-media-player", "stop"]),
        "resume" | "play" => simple(&["termux-media-player", "play"]),
        _ => None,
    }
}

fn b_mic(s: &str) -> Option<Job> {
    match s.trim().to_lowercase().as_str() {
        "start" => simple(&["termux-microphone-record", "-d"]),
        "stop" => simple(&["termux-microphone-record", "-q"]),
        _ => None,
    }
}

fn b_wallpaper(s: &str) -> Option<Job> {
    let p = s.trim();
    if p.is_empty() {
        return None;
    }
    simple(&["termux-wallpaper", "-f", p])
}

fn b_share(s: &str) -> Option<Job> {
    let p = s.trim();
    if p.is_empty() {
        return None;
    }
    simple(&["termux-share", "-a", "send", p])
}

fn b_download(s: &str) -> Option<Job> {
    let u = s.trim();
    if !(u.starts_with("http://") || u.starts_with("https://")) || u.contains(char::is_whitespace) {
        return None;
    }
    simple(&["termux-download", u])
}

fn run_sink(build: fn(&str) -> Option<Job>, text: &str, timeout: u64, name: &str) {
    match build(text) {
        None => log::info(&format!("{}: entrada invalida", name)),
        Some(j) => {
            if let Err(e) = runner::run(&j.argv, j.stdin.as_deref(), secs(timeout)) {
                log::info(&format!("{}: {}", name, e));
            }
        }
    }
}

// ------------------------------------------------------------------ estado (polling)

fn put(st: &Store, rel: &str, v: &str) {
    let v = v.trim();
    if !v.is_empty() && v != "null" {
        st.publish(rel, v);
    }
}

fn poll_battery(st: &Store) {
    let out = match runner::run(&argv(&["termux-battery-status"]), None, secs(20)) {
        Ok(o) => o,
        Err(e) => {
            log::info(&format!("battery: {}", e));
            return;
        }
    };
    let g = |k: &str| json::get(&out, k).unwrap_or_default();

    let status = match g("status").as_str() {
        "CHARGING" => "Charging",
        "DISCHARGING" => "Discharging",
        "FULL" => "Full",
        "NOT_CHARGING" => "Not charging",
        _ => "Unknown",
    };
    let health = util::nice(&g("health"));
    // sysfs usa decimos de grau; o Termux:API devolve graus
    let temp = g("temperature")
        .parse::<f64>()
        .map(|t| format!("{}", (t * 10.0).round() as i64))
        .unwrap_or_default();
    // sysfs usa microvolts; o Termux:API devolve milivolts
    let volt = g("voltage")
        .parse::<i64>()
        .map(|v| (v * 1000).to_string())
        .unwrap_or_default();
    let plugged = g("plugged");
    let online = |kind: &str| if plugged == kind { "1" } else { "0" };
    let capacity = g("percentage");
    let current = g("current");

    let b = "power_supply/battery/";
    put(st, &format!("{}type", b), "Battery");
    put(st, &format!("{}present", b), "1");
    put(st, &format!("{}capacity", b), &capacity);
    put(st, &format!("{}status", b), status);
    put(st, &format!("{}health", b), &health);
    put(st, &format!("{}technology", b), &g("technology"));
    put(st, &format!("{}temp", b), &temp);
    put(st, &format!("{}voltage_now", b), &volt);
    put(st, &format!("{}current_now", b), &current);
    put(st, &format!("{}cycle_count", b), &g("cycle"));
    put(st, &format!("{}charge_counter", b), &g("charge_counter"));
    put(st, &format!("{}json", b), &out);

    let mut uevent = String::new();
    uevent.push_str("POWER_SUPPLY_NAME=battery\nPOWER_SUPPLY_TYPE=Battery\n");
    uevent.push_str(&format!("POWER_SUPPLY_STATUS={}\n", status));
    uevent.push_str(&format!("POWER_SUPPLY_HEALTH={}\n", health));
    uevent.push_str("POWER_SUPPLY_PRESENT=1\n");
    uevent.push_str(&format!("POWER_SUPPLY_CAPACITY={}\n", capacity));
    uevent.push_str(&format!("POWER_SUPPLY_TEMP={}\n", temp));
    uevent.push_str(&format!("POWER_SUPPLY_VOLTAGE_NOW={}\n", volt));
    uevent.push_str(&format!("POWER_SUPPLY_CURRENT_NOW={}\n", current));
    st.publish("power_supply/battery/uevent", &uevent);

    put(st, "power_supply/ac/type", "Mains");
    put(st, "power_supply/ac/online", online("PLUGGED_AC"));
    put(st, "power_supply/usb/type", "USB");
    put(st, "power_supply/usb/online", online("PLUGGED_USB"));
    put(st, "power_supply/wireless/type", "Wireless");
    put(st, "power_supply/wireless/online", online("PLUGGED_WIRELESS"));
}

fn poll_wifi(st: &Store) {
    let out = match runner::run(&argv(&["termux-wifi-connectioninfo"]), None, secs(20)) {
        Ok(o) => o,
        Err(e) => {
            log::info(&format!("wifi: {}", e));
            return;
        }
    };
    let g = |k: &str| json::get(&out, k).unwrap_or_default();
    put(st, "net/wifi/ssid", &g("ssid"));
    put(st, "net/wifi/bssid", &g("bssid"));
    put(st, "net/wifi/ip", &g("ip"));
    put(st, "net/wifi/rssi", &g("rssi"));
    put(st, "net/wifi/link_speed_mbps", &g("link_speed_mbps"));
    put(st, "net/wifi/frequency_mhz", &g("frequency_mhz"));
    put(st, "net/wifi/mac", &g("mac_address"));
    put(st, "net/wifi/state", &g("supplicant_state"));
    put(st, "net/wifi/json", &out);
}

fn set_volume(stream: &str, v: &str) {
    let n: u32 = match v.trim().parse() {
        Ok(n) => n,
        Err(_) => return,
    };
    let n = n.to_string();
    if let Err(e) = runner::run(&argv(&["termux-volume", stream, n.as_str()]), None, secs(10)) {
        log::info(&format!("volume {}: {}", stream, e));
    }
}

fn poll_audio(st: &Store) {
    let out = match runner::run(&argv(&["termux-volume"]), None, secs(15)) {
        Ok(o) => o,
        Err(e) => {
            log::info(&format!("audio: {}", e));
            return;
        }
    };
    for obj in json::objects(&out) {
        let stream = match json::get(obj, "stream") {
            Some(s) if !s.is_empty() && s.chars().all(|c| c.is_ascii_alphanumeric() || c == '_') => s,
            _ => continue,
        };
        let vol = json::get(obj, "volume").unwrap_or_default();
        let max = json::get(obj, "max_volume").unwrap_or_default();
        let name = stream.clone();
        st.sync_rw(&format!("audio/{}/volume", stream), &vol, move |v| set_volume(&name, &v));
        put(st, &format!("audio/{}/max_volume", stream), &max);
    }
}

fn set_brightness(v: &str) {
    let v = v.trim().to_lowercase();
    let arg = if v == "auto" {
        v
    } else {
        match v.parse::<u32>() {
            Ok(n) => n.min(255).to_string(),
            Err(_) => return,
        }
    };
    if let Err(e) = runner::run(&argv(&["termux-brightness", arg.as_str()]), None, secs(10)) {
        log::info(&format!("brightness: {}", e));
    }
}

fn poll_brightness(st: &Store) {
    match runner::run(&argv(&["termux-brightness", "get"]), None, secs(10)) {
        Ok(o) => {
            if let Some(n) = util::first_int(&o) {
                st.sync_rw("backlight/screen/brightness", &n, |v| set_brightness(&v));
            }
        }
        Err(e) => log::info(&format!("brightness get: {}", e)),
    }
}

fn set_torch(v: &str) {
    let on = !matches!(v.trim(), "0" | "off" | "false");
    let arg = if on { "on" } else { "off" };
    if let Err(e) = runner::run(&argv(&["termux-torch", arg]), None, secs(10)) {
        log::info(&format!("torch: {}", e));
    }
}

fn spawn_poll(name: &'static str, every: u64, st: Arc<Store>, f: fn(&Store)) {
    let every = every * util::poll_scale();
    let _ = thread::Builder::new()
        .name(name.to_string())
        .stack_size(256 * 1024)
        .spawn(move || loop {
            f(&st);
            thread::sleep(Duration::from_secs(every));
        });
}

// ------------------------------------------------------------------ sensores (dinamicos)

fn start_sensors(root: &Path) {
    let root = root.to_path_buf();
    let _ = thread::Builder::new()
        .name("txd-sensors".to_string())
        .stack_size(256 * 1024)
        .spawn(move || {
            let out = match runner::run(&argv(&["termux-sensor", "-l"]), None, secs(30)) {
                Ok(o) => o,
                Err(e) => {
                    log::info(&format!("sensores: {}", e));
                    return;
                }
            };
            let mut used: Vec<String> = Vec::new();
            for name in json::string_array(&out, "sensors") {
                let base = util::slug(&name);
                if base.is_empty() {
                    continue;
                }
                let mut slug = base.clone();
                let mut n = 2;
                while used.contains(&slug) {
                    slug = format!("{}_{}", base, n);
                    n += 1;
                }
                used.push(slug.clone());
                let cmd = argv(&["termux-sensor", "-s", name.as_str(), "-n", "1"]);
                let path = root.join("sensors").join(&slug);
                if let Err(e) = fifo::serve_lazy(path, move || produce(&cmd, 20, None)) {
                    log::info(&format!("sensor {}: {}", slug, e));
                }
            }
        });
}

// ------------------------------------------------------------------ README

fn readme() -> String {
    let mut s = String::new();
    s.push_str(&format!("txd {} - funcoes do Android como arquivos\n\n", VERSION));
    s.push_str("LER (cat): o valor e calculado na hora; pode demorar alguns segundos.\n");
    s.push_str("  Dica: use `timeout 10 cat arquivo`; se o txd cair, o cat fica esperando.\n");
    for l in LAZY {
        s.push_str(&format!("  {}\n", l.path));
    }
    s.push_str("  sensors/<nome>   (um por sensor; veja sensors/list)\n\n");
    s.push_str("ESCREVER (echo ... > arquivo): executa uma acao.\n");
    for k in SINKS {
        s.push_str(&format!("  {:<22} {}\n", k.path, k.help));
    }
    s.push_str("\nLER e ESCREVER (arquivo normal; mudar o conteudo aplica no Android):\n");
    s.push_str("  backlight/screen/brightness   0-255 ou auto (max em max_brightness)\n");
    s.push_str("  leds/torch/brightness         1 liga, 0 desliga a lanterna\n");
    s.push_str("  audio/<stream>/volume         alarm, call, music, notification, ring, system\n\n");
    s.push_str("SOMENTE LEITURA (atualizados periodicamente):\n");
    s.push_str("  power_supply/{battery,ac,usb,wireless}/...   (formato do sysfs)\n");
    s.push_str("  net/wifi/{ssid,bssid,ip,rssi,link_speed_mbps,frequency_mhz,mac,state,json}\n");
    s.push_str("  audio/<stream>/max_volume\n\n");
    s.push_str("Controle: txd status | txd ping | txd stop    Log: .txd.log\n");
    s.push_str("Intervalos de polling: variavel TXD_POLL_SCALE (multiplicador, padrao 1).\n");
    s
}

// ------------------------------------------------------------------ inicio

pub fn start(root: &Path, store: Arc<Store>) -> Counts {
    let mut counts = Counts { lazy: 0, sinks: 0 };

    for l in LAZY {
        let cmd = argv(l.argv);
        let (timeout, key) = (l.timeout, l.key);
        match fifo::serve_lazy(root.join(l.path), move || produce(&cmd, timeout, key)) {
            Ok(()) => counts.lazy += 1,
            Err(e) => log::info(&format!("lazy {}: {}", l.path, e)),
        }
    }

    for s in SINKS {
        let (build, timeout, name) = (s.build, s.timeout, s.path);
        match fifo::serve_sink(root.join(s.path), move |text: String| {
            run_sink(build, &text, timeout, name)
        }) {
            Ok(()) => counts.sinks += 1,
            Err(e) => log::info(&format!("sink {}: {}", s.path, e)),
        }
    }

    // arquivos leitura/escrita que existem desde o inicio
    store.sync_rw("leds/torch/brightness", "0", |v| set_torch(&v));
    store.publish("leds/torch/max_brightness", "1");
    store.publish("backlight/screen/max_brightness", "255");
    store.publish("README", &readme());

    Arc::clone(&store).watch();
    spawn_poll("txd-battery", 30, Arc::clone(&store), poll_battery);
    spawn_poll("txd-wifi", 60, Arc::clone(&store), poll_wifi);
    spawn_poll("txd-audio", 60, Arc::clone(&store), poll_audio);
    spawn_poll("txd-bright", 30, Arc::clone(&store), poll_brightness);
    start_sensors(root);

    counts
}
