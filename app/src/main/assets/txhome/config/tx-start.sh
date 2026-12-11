# ~/.tx-start.sh — executado (com ".") pelo servico tx-home sempre que o X precisa subir.
# Edite livremente. Deve ser idempotente: pode rodar mais de uma vez.
export DISPLAY=:0
export XDG_RUNTIME_DIR="${TMPDIR:-$PREFIX/tmp}"

# servidor X
if [ ! -S "$XDG_RUNTIME_DIR/.X11-unix/X0" ]; then
    termux-x11 :0 >/dev/null 2>&1 &
    for _ in $(seq 1 50); do [ -S "$XDG_RUNTIME_DIR/.X11-unix/X0" ] && break; sleep 0.2; done
fi

# audio (PulseAudio via TCP local)
if command -v pulseaudio >/dev/null 2>&1; then
    pulseaudio --check 2>/dev/null || pulseaudio --start --exit-idle-time=-1 \
        --load="module-native-protocol-tcp auth-ip-acl=127.0.0.1 auth-anonymous=1" >/dev/null 2>&1
    export PULSE_SERVER=127.0.0.1
fi

# desktop: XFCE se instalado, senao openbox
if command -v xfce4-session >/dev/null 2>&1; then
    pgrep -x xfce4-session >/dev/null || { dbus-launch --exit-with-session xfce4-session >/dev/null 2>&1 & }
elif command -v openbox-session >/dev/null 2>&1; then
    pgrep -x openbox >/dev/null || { openbox-session >/dev/null 2>&1 & }
fi
