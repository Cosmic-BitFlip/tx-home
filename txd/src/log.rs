//! Log em arquivo ($ROOT/.txd.log). O daemon nunca escreve em stdout/stderr
//! enquanto roda, para nao acumular saida no processo que o iniciou.
use std::fs::{self, File, OpenOptions};
use std::io::Write;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, OnceLock};
use std::time::{SystemTime, UNIX_EPOCH};

const MAX_BYTES: u64 = 512 * 1024;

static STATE: OnceLock<Mutex<State>> = OnceLock::new();

struct State {
    file: File,
    path: PathBuf,
    written: u64,
}

pub fn init(root: &Path) {
    let path = root.join(".txd.log");
    if let Ok(m) = fs::metadata(&path) {
        if m.len() > MAX_BYTES {
            let _ = fs::rename(&path, root.join(".txd.log.old"));
        }
    }
    if let Ok(file) = OpenOptions::new().create(true).append(true).open(&path) {
        let _ = STATE.set(Mutex::new(State { file, path, written: 0 }));
    }
}

pub fn info(msg: &str) {
    let m = match STATE.get() {
        Some(m) => m,
        None => return,
    };
    let mut st = match m.lock() {
        Ok(g) => g,
        Err(_) => return,
    };
    let ts = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0);
    let line = format!("[{}] {}\n", ts, msg);
    let _ = st.file.write_all(line.as_bytes());
    st.written += line.len() as u64;
    if st.written > MAX_BYTES {
        let old = st.path.with_extension("log.old");
        let _ = fs::rename(&st.path, old);
        if let Ok(f) = OpenOptions::new().create(true).append(true).open(&st.path) {
            st.file = f;
            st.written = 0;
        }
    }
}
