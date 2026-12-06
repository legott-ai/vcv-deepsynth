# DeepSynth for VCV Rack 2

Free open-source (`GPL-3.0-or-later`) AI modular synthesizer plugin suite by **Zero Coding Startup LLC**.

- Product page: https://deepsynth.ai/vcv
- Documentation: https://deepsynth.ai/docs/vcv
- Free account sign-in (50 daily credits): https://deepsynth.ai/signin

## Included Modules

1. **DeepSynth RackBuilder (`16 HP`)** — Describe a sound or role in plain text and watch DeepSynth spawn, cable, and dial a balanced modular patch using your own installed VCV Rack modules (`MY MODULES`, `STUDIO PRO`, or `FUNDAMENTAL`), with step-by-step live patching animation and single-step Undo/Redo.
2. **DeepSynth Conductor (`20 HP`)** — Generates multi-section arrangements from a prompt and outputs 16 synchronized CV/Gate/Clock/Energy lanes (`CLK`, `BAR`, `SECT`, `ENRG`, `SWEEP`, `KICK G/L`, `HAT G/L`, `BASS V/G/C`, `LEAD V/G/C`, `PAD L`).
3. **DeepSynth PatchPilot (`18 HP`)** — Natural-language rack parameter steering (English or Korean) with 8 `ParamHandle` learn slots, smooth A->B `MORPH` knob/CV, Snapshot A reset, Revert, and VCV Rack Undo/Redo.

## Install (macOS Apple Silicon)

1. Download `DeepSynth-2.0.0-mac-arm64.vcvplugin` from [GitHub Releases](https://github.com/legott-ai/vcv-deepsynth/releases/tag/v2.0.0).
2. Copy it into `~/Library/Application Support/Rack2/plugins-mac-arm64/` (or double-click / drop it onto VCV Rack 2) and restart VCV Rack 2.
3. Click **Sign in** on any DeepSynth module to connect your free `deepsynth.ai` account (50 free credits per day, resetting at 00:00 UTC).

## Build from Source

Requires VCV Rack 2 SDK (`2.6.6` or compatible) and `libcurl` development headers.

```bash
export RACK_DIR=/path/to/Rack-SDK
make -j4 dist
```

This creates `dist/DeepSynth-<version>-<arch>.vcvplugin`.

## License

Copyright (C) 2026 Zero Coding Startup LLC.
Licensed under the **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**. See [LICENSE](LICENSE).
