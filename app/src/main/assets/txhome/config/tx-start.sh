# ~/.tx-start.sh — executado (com ".") toda vez que voce aperta Home.
# Edite livremente: suba o WM/desktop que quiser aqui.
export DISPLAY=:0
export XDG_RUNTIME_DIR="${TMPDIR:-$PREFIX/tmp}"

# sobe o servidor X se ainda nao estiver de pe
if [ ! -S "$XDG_RUNTIME_DIR/.X11-unix/X0" ]; then
    termux-x11 :0 >/dev/null 2>&1 &
    for _ in $(seq 1 50); do [ -S "$XDG_RUNTIME_DIR/.X11-unix/X0" ] && break; sleep 0.2; done
fi

# sobe o WM so uma vez (troque por xfce4-session, i3, etc.)
pgrep -x openbox >/dev/null || { openbox-session >/dev/null 2>&1 & }
