mod control;
mod fifo;
mod json;
mod log;
mod nodes;
mod runner;
mod store;
mod util;

use std::fs;
use std::io;
use std::os::unix::fs::PermissionsExt;
use std::sync::Arc;
use std::time::Instant;

fn usage() {
    println!("txd {} - funcoes do Android como arquivos", control::VERSION);
    println!();
    println!("uso: txd [run]      inicia o daemon");
    println!("     txd status     mostra o estado do daemon");
    println!("     txd ping       testa se esta rodando");
    println!("     txd stop       encerra o daemon");
    println!();
    println!("pasta: {}", util::root_dir().display());
}

fn run_daemon() -> i32 {
    let root = util::root_dir();
    if let Err(e) = fs::create_dir_all(&root) {
        eprintln!("txd: nao consegui criar {}: {}", root.display(), e);
        return 1;
    }
    let _ = fs::set_permissions(&root, fs::Permissions::from_mode(0o700));

    let sock = root.join(".txd.sock");
    let listener = match control::bind_singleton(&sock) {
        Ok(l) => l,
        Err(e) if e.kind() == io::ErrorKind::AddrInUse => {
            eprintln!("txd: ja esta rodando");
            return 0;
        }
        Err(e) => {
            eprintln!("txd: nao consegui abrir {}: {}", sock.display(), e);
            return 1;
        }
    };

    log::init(&root);
    log::info(&format!("txd {} iniciando em {}", control::VERSION, root.display()));

    let store = Arc::new(store::Store::new(root.clone()));
    let counts = nodes::start(&root, Arc::clone(&store));
    log::info(&format!("{} leituras, {} acoes", counts.lazy, counts.sinks));

    let info = Arc::new(control::Info {
        started: Instant::now(),
        root,
        lazy: counts.lazy,
        sinks: counts.sinks,
    });
    control::serve(listener, sock, info);
    0
}

fn main() {
    let arg = std::env::args().nth(1).unwrap_or_else(|| "run".to_string());
    let code = match arg.as_str() {
        "run" => run_daemon(),
        "ping" | "status" | "stop" => control::client(&arg),
        "-h" | "--help" | "help" => {
            usage();
            0
        }
        other => {
            eprintln!("txd: comando desconhecido: {}", other);
            usage();
            2
        }
    };
    std::process::exit(code);
}
