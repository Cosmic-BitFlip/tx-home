# tx-home

One APK that turns an Android phone into a Linux desktop: Termux (terminal + bootstrap), Termux:X11 (X server) and
Termux:API, all inside the single `com.termux` package. The fullscreen X11 session is the Home screen; the terminal is optional.

## What it does

- **Home launcher.** `HomeActivity` (category `HOME`) installs the embedded commands, runs `~/.tx-start.sh` in the
  background and opens X11 fullscreen. While the X server is still starting you only see a black screen; the
  "Not connected" screen appears only if the server takes more than 8 seconds.
- **Embedded Termux:API.** The `termux-*` commands work without the separate Termux:API app (the receiver and the socket
  live in the same process).
- **Android apps on the desktop.** Every launcher app becomes `~/.local/share/applications/android-<package>.desktop`
  (with a PNG icon), kept in sync when apps are installed, updated or removed. `Exec=android-launch <package>` opens the
  app through Android.
- **First run.** If the bootstrap or the setup is missing, Home opens the terminal and runs `tx-home-setup`
  (updates packages and installs `x11-repo`, `xkeyboard-config`, `dbus`, `openbox` and `xterm`, then runs
  `termux-setup-storage`). After that, Home opens the desktop.

## Your desktop

`~/.tx-start.sh` is sourced every time you press Home. A default one is copied on first run (X server + openbox);
edit it to start whatever you want (i3, polybar, rofi, ...). Keep it idempotent, because it runs on every Home press.

## Build

Push to GitHub, then **Actions > Build**. The workflow fetches the termux-x11 submodules (they are not part of the repo),
builds the debug APK and, when the signing secrets exist, publishes it as a pre-release named `latest`:

```
https://github.com/<user>/<repo>/releases/download/latest/tx-home.apk
```

The default ABI is `arm64-v8a`. For others: `./gradlew assembleDebug -PtxAbis=arm64-v8a,x86_64`.

### Signing key

Android only updates an installed app when the new APK is signed with the same key, and the X loader checks the
signature at runtime, so keep the same key for every build and back it up.

Add two repository secrets (**Settings > Secrets and variables > Actions**):

| Secret | Value |
| --- | --- |
| `TX_KEYSTORE_B64` | your keystore, base64 on one line: `base64 -w0 my.jks` |
| `TX_KEYSTORE_PASSWORD` | the keystore password (also used as the key password) |

The key alias defaults to `alias`. It can be changed with the optional environment variables `TX_KEY_ALIAS` and
`TX_KEY_PASSWORD`. Without the secrets (forks, local builds) the project builds with a throwaway key generated in
`.signing/`; such APKs cannot update an installation made with another key, and no release is published.
Never commit a keystore (`*.jks` is ignored).

## Testing

The package stays `com.termux` (the official bootstrap has that path baked in). Install it in an isolated profile
(Shelter, private space or another user), never over your regular Termux.

## License

Based on [termux-app](https://github.com/termux/termux-app) and [termux-x11](https://github.com/termux/termux-x11),
[termux-api](https://github.com/termux/termux-api); GPLv3. See `LICENSE.md` and `termux-shared/LICENSE.md`.
