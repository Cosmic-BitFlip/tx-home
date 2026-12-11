//! Executa um comando (sem shell: nao ha injecao) com limite de tempo.
use std::io::{Read, Write};
use std::process::{Command, Stdio};
use std::sync::mpsc;
use std::thread;
use std::time::{Duration, Instant};

/// Maximo de bytes lidos da saida de um comando.
const MAX_OUT: u64 = 1024 * 1024;

pub fn run(argv: &[String], stdin: Option<&str>, timeout: Duration) -> Result<String, String> {
    if argv.is_empty() {
        return Err("comando vazio".to_string());
    }
    let mut cmd = Command::new(&argv[0]);
    cmd.args(&argv[1..])
        .stdin(if stdin.is_some() { Stdio::piped() } else { Stdio::null() })
        .stdout(Stdio::piped())
        .stderr(Stdio::piped());

    let mut child = cmd.spawn().map_err(|e| format!("{}: {}", argv[0], e))?;

    if let Some(data) = stdin {
        if let Some(mut si) = child.stdin.take() {
            let _ = si.write_all(data.as_bytes());
            // si sai de escopo aqui: fecha o pipe e o filho ve EOF
        }
    }

    let out = child.stdout.take();
    let err = child.stderr.take();
    let (tx_out, rx_out) = mpsc::channel::<Vec<u8>>();
    let (tx_err, rx_err) = mpsc::channel::<Vec<u8>>();
    thread::spawn(move || {
        let mut buf = Vec::new();
        if let Some(o) = out {
            let _ = o.take(MAX_OUT).read_to_end(&mut buf);
        }
        let _ = tx_out.send(buf);
    });
    thread::spawn(move || {
        let mut buf = Vec::new();
        if let Some(e) = err {
            let _ = e.take(MAX_OUT).read_to_end(&mut buf);
        }
        let _ = tx_err.send(buf);
    });

    let start = Instant::now();
    let status = loop {
        match child.try_wait() {
            Ok(Some(st)) => break Some(st),
            Ok(None) => {}
            Err(e) => return Err(e.to_string()),
        }
        if start.elapsed() >= timeout {
            let _ = child.kill();
            let _ = child.wait();
            break None;
        }
        thread::sleep(Duration::from_millis(20));
    };

    let stdout = rx_out.recv_timeout(Duration::from_secs(2)).unwrap_or_default();
    let stderr = rx_err.recv_timeout(Duration::from_secs(2)).unwrap_or_default();

    match status {
        None => Err("tempo esgotado".to_string()),
        Some(st) if st.success() => Ok(String::from_utf8_lossy(&stdout).into_owned()),
        Some(st) => Err(format!(
            "saiu com {}: {}",
            st,
            String::from_utf8_lossy(&stderr).trim()
        )),
    }
}
