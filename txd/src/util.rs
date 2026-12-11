use std::env;
use std::path::PathBuf;

/// $PREFIX do Termux.
pub fn prefix() -> PathBuf {
    env::var_os("PREFIX")
        .map(PathBuf::from)
        .unwrap_or_else(|| PathBuf::from("/data/data/com.termux/files/usr"))
}

/// Pasta onde os "dispositivos" aparecem. Pode ser trocada com TXD_ROOT.
pub fn root_dir() -> PathBuf {
    env::var_os("TXD_ROOT")
        .map(PathBuf::from)
        .unwrap_or_else(|| prefix().join("var/android"))
}

/// Caminho completo de um comando em $PREFIX/bin.
pub fn bin(name: &str) -> String {
    prefix().join("bin").join(name).to_string_lossy().into_owned()
}

/// Multiplicador dos intervalos de polling (TXD_POLL_SCALE, padrao 1).
pub fn poll_scale() -> u64 {
    env::var("TXD_POLL_SCALE")
        .ok()
        .and_then(|v| v.trim().parse::<u64>().ok())
        .filter(|v| *v >= 1)
        .unwrap_or(1)
}

/// "BMI160 Accelerometer" -> "bmi160_accelerometer"
pub fn slug(s: &str) -> String {
    let mut out = String::new();
    let mut last_us = true;
    for c in s.chars() {
        if c.is_ascii_alphanumeric() {
            out.push(c.to_ascii_lowercase());
            last_us = false;
        } else if !last_us {
            out.push('_');
            last_us = true;
        }
    }
    while out.ends_with('_') {
        out.pop();
    }
    out
}

/// "NOT_CHARGING" -> "Not charging"
pub fn nice(s: &str) -> String {
    let lower = s.trim().to_lowercase().replace('_', " ");
    let mut chars = lower.chars();
    match chars.next() {
        Some(f) => f.to_uppercase().collect::<String>() + chars.as_str(),
        None => String::new(),
    }
}

/// Primeiro numero inteiro (so digitos) encontrado no texto.
pub fn first_int(s: &str) -> Option<String> {
    let digits: String = s
        .chars()
        .skip_while(|c| !c.is_ascii_digit())
        .take_while(|c| c.is_ascii_digit())
        .collect();
    if digits.is_empty() {
        None
    } else {
        Some(digits)
    }
}
