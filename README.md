# FireMirror Personal

An AirPlay screen-mirroring receiver for the **Fire TV Stick 4K** (1st and 2nd gen). Needs Fire OS 6 (Android 7.1) or later.
iPhones and iPads list it under Screen Mirroring as **Fire TV Mirror**.

It is for personal use only. It has no accounts, payments, analytics or store listing.

**Download:** https://github.com/Millnr/dinaTVcast/releases/latest/download/FireMirror-Personal.apk
(short link for the Fire TV: `tinyurl.com/22wjbv6m`)
This link always points to the newest build: every push to `main` rebuilds the app and replaces the file in the
`latest-apk` release.

## Install on the Fire TV

### 1. Turn on Developer Options and ADB

1. Go to **Settings > My Fire TV > About**.
2. Highlight **Fire TV Stick** (the first entry) and press the select button on the remote **7 times**,
   until it says you are a developer.
3. Press Back. **Settings > My Fire TV > Developer options** is now there.
4. Turn on **ADB debugging**.
5. Turn on **Install unknown apps** (or **Apps from Unknown Sources**). If the setting is a list, allow
   **Downloader**.

### 2a. Install with the Downloader app (on the TV only)

1. Install **Downloader** (by AFTVnews) from the Amazon Appstore. Search for "Downloader".
2. Open it, allow access to files, and type this short URL in the URL box:

   ```
   tinyurl.com/22wjbv6m
   ```

   It redirects to the full link,
   `https://github.com/Millnr/dinaTVcast/releases/latest/download/FireMirror-Personal.apk`, which you can also type.

3. Select **Go**. When the download finishes, choose **Install**. Choose **Delete** afterwards to free the
   space (about 3 MB).

To update, repeat step 2. The APK is always signed with the same key, so it installs over the old version.

### 2b. Install from a computer with ADB

Find the TV's IP address in **Settings > My Fire TV > About > Network** (the app's waiting screen also shows it).

```
adb connect <tv-ip>:5555
adb install -r FireMirror-Personal.apk
```

Accept the "Allow USB debugging?" prompt on the TV the first time.

### 3. Optional: let the app come to the front when mirroring starts

The receiver runs as a foreground service, so iPhones and iPads can find it even while you use another app
or the screen is off. When a session starts, the app brings itself to the front. Android 10 and later allow
that only after this one-time grant:

```
adb connect <tv-ip>:5555
adb shell appops set com.firemirror.personal SYSTEM_ALERT_WINDOW allow
```

Without it, mirroring still works while the app is open. Start the app once after each TV reboot (Fire OS
gives sideloaded apps no reliable start-at-boot).

## Use

1. Open **FireMirror Personal**. The screen shows **Ready to mirror: Fire TV Mirror** and the TV's IP address.
2. On the iPhone or iPad: **Control Center > Screen Mirroring > Fire TV Mirror**.
3. The TV goes full screen and stays awake while mirroring.
4. Press **Back** on the remote to end the session and return to the waiting screen. Press Back on the waiting
   screen to leave the app (the receiver keeps running in the background).

The app is controlled only with the remote: no touch, no menus.

Only one device mirrors at a time. Starting on a second device ends the first one's session.

## Logs

Connect with ADB (see 2b), clear the log, try to mirror once, then save it:

```
adb logcat -c
adb logcat -v time -s airplay rtsp pair fairplay mirror FireMirror FireMirrorVideo FireMirrorAudio FireMirrorNative AndroidRuntime DEBUG libc
```

`rtsp` shows every request (`>`) and response (`<`) with a connection number (`#1`), except the periodic
`/feedback`. Device names and keys are not logged.

## Known limitations

- **Protected content shows black.** Netflix, Disney+, Apple TV+ and other DRM (FairPlay) video, and many
  apps that block screen recording, show black or stop. This is by design on the sender side and cannot be
  worked around.
- Only screen mirroring (H.264 or H.265). Sending a video URL with the AirPlay "Play on TV" button (HLS, as YouTube
  or Safari video do) is not supported; mirror the screen instead.
- No 4K mirroring: this receiver asks for at most 1080p. The iPhone or iPad chooses H.264 or H.265.
- No PIN or password, and no HomeKit pairing. Anyone on your Wi-Fi can mirror to the TV.
- Audio and video are played as they arrive. Their sync and delay are not tuned yet (typically a fraction of
  a second).
- Wi-Fi drop: the receiver restarts itself and advertises again once the network is back. A session that was
  running is ended; start mirroring again on the iPhone or iPad.
- Rotating the iPhone or iPad resizes the picture (letterboxed); a short freeze during rotation is normal.
- This is an unofficial receiver. A future iOS release could change the protocol and break it.

## How it works

| Part | Where |
| --- | --- |
| mDNS advertising of `_airplay._tcp` and `_raop._tcp` (NsdManager), TXT values from UxPlay | `airplay/AirPlayAdvertiser.kt`, `airplay/AirPlayConfig.kt` |
| RTSP/HTTP server on port 7000: `/info`, pair-setup, pair-verify, FairPlay `fp-setup`, SETUP, RECORD, TEARDOWN | `cpp/airplay/raop*.c`, `httpd.c`, `pairing.c`, `fairplay_playfair.c` |
| Mirror stream: AES-CTR decrypt, H.264/H.265 NAL to Annex-B | `cpp/airplay/raop_rtp_mirror.c` |
| Video: MediaCodec (low-latency) to a full-screen SurfaceView | `media/VideoDecoder.kt`, `MainActivity.kt` |
| Audio: RTP, AES-CBC decrypt, AAC-ELD/AAC-LC through MediaCodec or ALAC decoded natively, then AudioTrack | `cpp/airplay/raop_rtp.c`, `cpp/jni_bridge.c`, `media/AudioPlayer.kt` |
| Foreground service, Wi-Fi/multicast/CPU locks, network-change restart | `MirrorService.kt` |

The native code is a port of RPiPlay's and UxPlay's `lib/` to the NDK. Their OpenSSL and libplist uses are
replaced by small bundled libraries (see below), so the APK has no large dependencies (about 3 MB).

The receiver's identity (an Ed25519 key and a random, locally administered MAC used as `deviceid`) is created
on first launch and kept, so iPhones and iPads see the same receiver every time.

## Build

Requirements: JDK 17, Android SDK platform 30, NDK 26.1.10909125, CMake 3.22.1.

```
./gradlew assembleDebug          # app/build/outputs/apk/debug/app-debug.apk
./gradlew testDebugUnitTest      # TXT records, config values, helpers
bash native-tests/run.sh         # host build of the native layer with ASan/UBSan, protocol end-to-end test
```

`.github/workflows/release.yml` runs these on every push to `main` (and on demand) and publishes the APK as
`FireMirror-Personal.apk` in the `latest-apk` release.

The debug key in `app/debug.keystore` (password `android`) is deliberately public. It only makes sure every
build can be installed over the previous one.

## Licence

This project is licensed under the **GNU General Public License v3.0** (see `LICENSE`), because it contains
code ported from GPLv3 projects:

- **UxPlay** (https://github.com/FDH2/UxPlay), GPLv3: TXT record values, `/info` reply and protocol handling.
- **RPiPlay** (https://github.com/FD-/RPiPlay), GPLv3, itself based on dsafa22's AirplayServer and
  shairplay by Juho Vähä-Herttua: `app/src/main/cpp/airplay/`.

Bundled third-party code, each under its own licence (files kept next to the code):

- playfair (FairPlay), GPLv3: `cpp/airplay/playfair/`
- llhttp, MIT: `cpp/airplay/llhttp/`
- tiny-AES-c, Unlicense: `cpp/third_party/aes/`
- orlp/ed25519, zlib licence: `cpp/third_party/ed25519/`
- curve25519-donna, BSD-3-Clause: `cpp/third_party/curve25519/`
- ALAC decoder by David Hammerton (from shairport), MIT-style: `cpp/third_party/alac/`

AirPlay, iPhone and iPad are trademarks of Apple Inc. Fire TV is a trademark of Amazon.com, Inc. This project is
not affiliated with either company.
