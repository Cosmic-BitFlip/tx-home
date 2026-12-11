//! "Arquivos magicos" feitos com FIFOs (pipes nomeados), sem FUSE:
//!  - lazy: o valor e calculado so quando alguem le (cat arquivo);
//!  - sink: quando alguem escreve (echo x > arquivo), uma acao e executada.
use std::ffi::CString;
use std::fs::{self, File, OpenOptions};
use std::io::{self, Read, Write};
use std::os::raw::c_char;
use std::os::unix::ffi::OsStrExt;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use crate::log;

extern "C" {
    fn mkfifo(path: *const c_char, mode: u32) -> i32;
}

/// Maximo de bytes aceitos numa escrita em um sink.
const MAX_INPUT: u64 = 64 * 1024;
const STACK: usize = 256 * 1024;

static CREATED: Mutex<Vec<PathBuf>> = Mutex::new(Vec::new());

pub fn make_fifo(path: &Path) -> io::Result<()> {
    let _ = fs::remove_file(path);
    if let Some(dir) = path.parent() {
        fs::create_dir_all(dir)?;
    }
    let c = CString::new(path.as_os_str().as_bytes())
        .map_err(|_| io::Error::new(io::ErrorKind::InvalidInput, "caminho invalido"))?;
    let rc = unsafe { mkfifo(c.as_ptr(), 0o600) };
    if rc != 0 {
        return Err(io::Error::last_os_error());
    }
    if let Ok(mut v) = CREATED.lock() {
        v.push(path.to_path_buf());
    }
    Ok(())
}

/// Remove os FIFOs criados (evita `cat` pendurado depois que o daemon sai).
pub fn cleanup() {
    if let Ok(v) = CREATED.lock() {
        for p in v.iter() {
            let _ = fs::remove_file(p);
        }
    }
}

/// Arquivo "so leitura" calculado sob demanda.
pub fn serve_lazy<F>(path: PathBuf, produce: F) -> io::Result<()>
where
    F: Fn() -> String + Send + 'static,
{
    make_fifo(&path)?;
    let name = path.display().to_string();
    thread::Builder::new()
        .name("txd-lazy".to_string())
        .stack_size(STACK)
        .spawn(move || loop {
            // open(O_WRONLY) bloqueia ate aparecer um leitor
            let mut f = match OpenOptions::new().write(true).open(&path) {
                Ok(f) => f,
                Err(e) => {
                    log::info(&format!("lazy {}: open: {}", name, e));
                    thread::sleep(Duration::from_secs(1));
                    continue;
                }
            };
            let data = produce();
            let _ = f.write_all(data.as_bytes());
            // f fecha aqui: o leitor ve EOF
        })?;
    Ok(())
}

/// Arquivo "so escrita": cada escrita dispara `handle(texto)` em outra thread.
pub fn serve_sink<F>(path: PathBuf, handle: F) -> io::Result<()>
where
    F: Fn(String) + Send + Sync + 'static,
{
    make_fifo(&path)?;
    let name = path.display().to_string();
    let handle = Arc::new(handle);
    thread::Builder::new()
        .name("txd-sink".to_string())
        .stack_size(STACK)
        .spawn(move || loop {
            // open(O_RDONLY) bloqueia ate aparecer um escritor
            let f = match File::open(&path) {
                Ok(f) => f,
                Err(e) => {
                    log::info(&format!("sink {}: open: {}", name, e));
                    thread::sleep(Duration::from_secs(1));
                    continue;
                }
            };
            let mut buf = Vec::new();
            let _ = f.take(MAX_INPUT).read_to_end(&mut buf);
            let text = String::from_utf8_lossy(&buf).into_owned();
            if !text.trim().is_empty() {
                let h = Arc::clone(&handle);
                let _ = thread::Builder::new()
                    .name("txd-job".to_string())
                    .stack_size(STACK)
                    .spawn(move || h(text));
            }
        })?;
    Ok(())
}
