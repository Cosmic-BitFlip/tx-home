//! Arquivos "de estado". Os somente-leitura sao reescritos pelo daemon;
//! os leitura/escrita (ex.: backlight/screen/brightness) tambem sao vigiados:
//! se voce muda o conteudo, o setter correspondente e executado.
use std::collections::HashMap;
use std::fs;
use std::io;
use std::os::unix::fs::PermissionsExt;
use std::path::{Path, PathBuf};
use std::sync::{Arc, Mutex};
use std::thread;
use std::time::Duration;

use crate::log;

type Setter = Arc<dyn Fn(String) + Send + Sync>;

struct Entry {
    last: String,
    setter: Setter,
}

pub struct Store {
    root: PathBuf,
    rw: Mutex<HashMap<PathBuf, Entry>>,
}

impl Store {
    pub fn new(root: PathBuf) -> Store {
        Store {
            root,
            rw: Mutex::new(HashMap::new()),
        }
    }

    fn path(&self, rel: &str) -> PathBuf {
        self.root.join(rel)
    }

    /// Atualiza um arquivo (somente leitura, ou leitura/escrita ja registrado).
    pub fn publish(&self, rel: &str, value: &str) {
        let p = self.path(rel);
        let mut map = match self.rw.lock() {
            Ok(m) => m,
            Err(_) => return,
        };
        match map.get_mut(&p) {
            Some(e) => {
                if write_file(&p, value, 0o600).is_ok() {
                    e.last = value.trim().to_string();
                }
            }
            None => {
                if let Err(err) = write_file(&p, value, 0o444) {
                    log::info(&format!("publish {}: {}", rel, err));
                }
            }
        }
    }

    /// Garante um arquivo leitura/escrita: cria na primeira vez, atualiza depois.
    pub fn sync_rw<F>(&self, rel: &str, value: &str, setter: F)
    where
        F: Fn(String) + Send + Sync + 'static,
    {
        let p = self.path(rel);
        let mut map = match self.rw.lock() {
            Ok(m) => m,
            Err(_) => return,
        };
        match map.get_mut(&p) {
            Some(e) => {
                if write_file(&p, value, 0o600).is_ok() {
                    e.last = value.trim().to_string();
                }
            }
            None => {
                if let Err(err) = write_file(&p, value, 0o600) {
                    log::info(&format!("sync_rw {}: {}", rel, err));
                    return;
                }
                map.insert(
                    p,
                    Entry {
                        last: value.trim().to_string(),
                        setter: Arc::new(setter),
                    },
                );
            }
        }
    }

    /// Thread que detecta escritas do usuario nos arquivos leitura/escrita.
    pub fn watch(self: Arc<Self>) {
        let _ = thread::Builder::new()
            .name("txd-watch".to_string())
            .stack_size(256 * 1024)
            .spawn(move || loop {
                thread::sleep(Duration::from_millis(500));
                let mut jobs: Vec<(Setter, String)> = Vec::new();
                if let Ok(mut map) = self.rw.lock() {
                    for (p, e) in map.iter_mut() {
                        if let Ok(cur) = fs::read_to_string(p) {
                            let cur = cur.trim().to_string();
                            if !cur.is_empty() && cur != e.last {
                                e.last = cur.clone();
                                jobs.push((Arc::clone(&e.setter), cur));
                            }
                        }
                    }
                }
                for (setter, value) in jobs {
                    let _ = thread::Builder::new()
                        .name("txd-set".to_string())
                        .stack_size(256 * 1024)
                        .spawn(move || setter(value));
                }
            });
    }
}

fn write_file(path: &Path, value: &str, mode: u32) -> io::Result<()> {
    if let Some(dir) = path.parent() {
        fs::create_dir_all(dir)?;
    }
    let name = path
        .file_name()
        .map(|n| n.to_string_lossy().into_owned())
        .unwrap_or_default();
    let tmp = path.with_file_name(format!(".{}.tmp", name));
    let _ = fs::remove_file(&tmp);
    let mut data = value.to_string();
    if !data.ends_with('\n') {
        data.push('\n');
    }
    fs::write(&tmp, data)?;
    fs::set_permissions(&tmp, fs::Permissions::from_mode(mode))?;
    fs::rename(&tmp, path)
}
