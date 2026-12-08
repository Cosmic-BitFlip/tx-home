# tx-home: primeira configuracao do desktop, so em shell interativo e so uma vez.
if [ -z "${TX_HOME_SETUP_CHECKED:-}" ] && [ -t 0 ] && [ ! -f "$HOME/.tx-home/setup-done" ]; then
    export TX_HOME_SETUP_CHECKED=1
    tx-home-setup
fi
