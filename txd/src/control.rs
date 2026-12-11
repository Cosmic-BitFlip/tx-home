//! Canal de controle: socket Unix em $ROOT/.txd.sock (pasta 0700, so o app acessa).
//! Tambem garante uma unica instancia do daemon.
use std::fs;
use std::io::{self, BufRead, BufReader, Read, Write};
use std::os::unix::fs::PermissionsExt;
use std::os::unix::net::{UnixListener, UnixStream};
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::thread;
use std::time::{Duration, Instant};

use crate::{fifo, log, util};

pub const VERSION: &str = env!("CARGO_PKG_VERSION");

pub struct Info {
    pub started: Instant,
    pub root: PathBuf,
    pub lazy: usize,
    pub sinks: usize,
}

/// Abre o socket. Se ja existe outro daemon vivo, devolve AddrInUse.
pub fn bind_singleton(path: &Path) -> io::Result<UnixListener> {
    match UnixListener::bind(path) {
        Ok(l) => finish_bind(l, path),
        Err(e) if e.kind() == io::ErrorKind::AddrInUse => {
            if UnixStream::connect(path).is_ok() {
                return Err(io::Error::new(io::ErrorKind::AddrInUse, "txd ja esta rodando"));
            }
            // socket velho de um daemon que morreu
            fs::remove_file(path)?;
            let l = UnixListener::bind(path)?;
            finish_bind(l, path)
        }
        Err(e) => Err(e),
    }
}

fn finish_bind(l: UnixListener, path: &Path) -> io::Result<UnixListener> {
    let _ = fs::set_permissions(path, fs::Permissions::from_mode(0o600));
    Ok(l)
}

/// Loop de aceitacao (bloqueia para sempre; "stop" encerra o processo).
pub fn serve(listener: UnixListener, sock_path: PathBuf, info: Arc<Info>) {
    for conn in listener.incoming() {
        match conn {
            Ok(stream) => {
                let info = Arc::clone(&info);
                let sp = sock_path.clone();
                let _ = thread::Builder::new()
                    .name("txd-ctl".to_string())
                    .stack_size(256 * 1024)
                    .spawn(move || handle(stream, &sp, &info));
            }
            Err(e) => {
                log::info(&format!("accept: {}", e));
                thread::sleep(Duration::from_millis(200));
            }
        }
    }
}

fn handle(stream: UnixStream, sock: &Path, info: &Info) {
    let mut line = String::new();
    {
        let mut reader = BufReader::new((&stream).take(128));
        if reader.read_line(&mut line).is_err() {
            return;
        }
    }
    let mut w = &stream;
    match line.trim() {
        "ping" => {
            let _ = w.write_all(b"pong\n");
        }
        "status" => {
            let _ = w.write_all(status(info).as_bytes());
        }
        "stop" => {
            let _ = w.write_all(b"bye\n");
            let _ = w.flush();
            log::info("stop recebido; encerrando");
            fifo::cleanup();
            let _ = fs::remove_file(sock);
            std::process::exit(0);
        }
        "" => {}
        _ => {
            let _ = w.write_all(b"erro: comando desconhecido\n");
        }
    }
}

fn status(info: &Info) -> String {
    format!(
        "txd {}\npid {}\nuptime {}s\nroot {}\nlazy {}\nsinks {}\n",
        VERSION,
        std::process::id(),
        info.started.elapsed().as_secs(),
        info.root.display(),
        info.lazy,
        info.sinks
    )
}

/// `txd ping|status|stop`
pub fn client(cmd: &str) -> i32 {
    let sock = util::root_dir().join(".txd.sock");
    let mut s = match UnixStream::connect(&sock) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("txd: nao esta rodando ({})", e);
            return 1;
        }
    };
    let _ = s.set_read_timeout(Some(Duration::from_secs(5)));
    if s.write_all(format!("{}\n", cmd).as_bytes()).is_err() {
        return 1;
    }
    let mut out = String::new();
    let _ = s.read_to_string(&mut out);
    print!("{}", out);
    0
}
