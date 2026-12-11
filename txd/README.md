# txd

Daemon do tx-home que expõe funções do Android como **arquivos** em
`$PREFIX/var/android/` (sem FUSE, sem root). Usa só a biblioteca padrão do Rust.

```sh
txd status        # estado do daemon (ele é iniciado pelo TxService)
cat $PREFIX/var/android/README   # lista tudo que existe
```

Três tipos de arquivo:

- **Leitura sob demanda** (`cat`): FIFO; o valor é calculado quando alguém lê.
  Ex.: `cat clipboard/get`, `cat location/latitude`, `cat sensors/list`.
- **Escrita = ação** (`echo x >`): FIFO; cada escrita dispara um `termux-*`.
  Ex.: `echo 300 > vibrator/vibrate`, `echo "oi" > notify/toast`.
- **Estado leitura/escrita**: arquivo normal; mudar o conteúdo aplica no Android.
  Ex.: `echo 120 > backlight/screen/brightness`, `echo 1 > leds/torch/brightness`.
  Os `power_supply/*` e `net/wifi/*` seguem o formato do sysfs e são só leitura.

Intervalos de atualização: `TXD_POLL_SCALE=2` dobra todos (menos consumo de bateria).
Log: `$PREFIX/var/android/.txd.log`.
