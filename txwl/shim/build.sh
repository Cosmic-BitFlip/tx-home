#!/data/data/com.termux/files/usr/bin/bash
# Compila a lib fake do Termux:GUI e instala em $PREFIX/lib/txwl (nao toca na lib original)
set -e
cd "$(dirname "$0")"
D="$PREFIX/lib/txwl"; mkdir -p "$D"
clang -O3 -shared -fPIC -Iinclude -Wl,-soname,libtermux-gui-c.so tgui_shim.c -o "$D/libtermux-gui-c.so" -ldl
install -m755 ../mango-wl "$PREFIX/bin/mango-wl"
echo "OK. Abra o tx-home em modo wayland e rode: mango-wl"
