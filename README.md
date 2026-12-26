# Realistic Clicks Engine

Geode `5.11.2` mod for Geometry Dash `2.2081` (`Android64` API 31+ / `Win64`).

Zero-truncation audio executor that preloads every `.wav` and `.ogg` sample into FMOD memory, plays full attacks and natural tails with channel overlap, and applies restrained humanization plus a non-muddy external-mic DSP chain.

## Pack Folder (No Scoped Storage Pickers)

The mod automatically creates both folders on first launch inside Geode's open config directory:

- `clicks/` — press samples (`.wav`, `.ogg`, recursive, no file count limit)
- `releases/` — optional release samples (`.wav`, `.ogg`, recursive, no file count limit)

On Android:
```
Android/media/com.geode.launcher/game/geode/config/realistic.clicks-engine/clicks
Android/media/com.geode.launcher/game/geode/config/realistic.clicks-engine/releases
```

## Build via GitHub Actions (1-Click)

1. Create a GitHub repository and push the contents of this folder.
2. Open the **Actions** tab and run **Build Geode Mod** (also runs automatically on push).
3. Download the compiled `.geode` artifact:
   - `geode-build-android64` (Android 12+, `arm64-v8a`, min SDK 31)
   - `geode-build-win64` (Windows x64)
   - `Build Output` (combined universal Android64 + Win64 `.geode` package)

## Local Build

```bash
export GEODE_SDK=/path/to/geode-sdk-v5.11.2
geode build
```

## Controls Inside the Mod UI

Accessible from **Pause Menu** (minimalist waveform button in top-right) and from **Geode Mod Settings -> Engine Control Panel -> Open**.

- **Reload Pack** — rescan `clicks/` and `releases/` without restarting.
- **Test Click** — trigger a random click sample with live humanization and DSP.
- **Auto-Tune Pack** — non-destructively inspect PCM peak, RMS, pack size, and zero-crossing brightness via FMOD `Sound::lock`, apply calibrated settings, and show an `FLAlertLayer` report.
