# Third-party notices

Khensu Mixing is free software: you can redistribute it and/or modify it under
the terms of the **GNU Affero General Public License, version 3 or (at your
option) any later version** (see [`LICENSE`](LICENSE)). It is distributed in
the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the
implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

**Source code and releases:** https://github.com/KhensuLabs/khensu-mixing -
the complete corresponding source of every release, under the same license,
and each release's installers.

Khensu Mixing builds on the components below. Each keeps its own license. The
C++ libraries' texts ship in the `licenses` folder (below); the Python
packages' licenses are in `local-services/runtime/Lib/site-packages/*.dist-info/`
of an installed copy.

## Linked into the app and the plugins (C++)

Versions are the reviewed pins the build checks (`cmake/VerifyPin.cmake`).
The full licence texts ship in a `licenses` folder: beside this file in an
installed copy (`licenses` in the install folder), inside each VST3, ARA and
AU bundle the installers place (`Contents/Resources/licenses`, with LICENSE and
this file), and in the macOS plug-in archive (`Licenses`). In the
source tree they are in [`packaging/licenses/`](packaging/licenses/).

| Component | Version | Licence (SPDX) | Compiled into | Licence text |
|---|---|---|---|---|
| [JUCE](https://github.com/juce-framework/JUCE) | 8.0.14 (2cdfca8f) | AGPL-3.0-only (used under the AGPL) | app, plugins | `JUCE-LICENSE.md` |
| [SQLiteCpp](https://github.com/SRombauts/SQLiteCpp) | 3.3.1 (fe6086c1) | MIT | app, plugins | `SQLiteCpp-LICENSE.txt` |
| [SQLite](https://sqlite.org) (bundled with SQLiteCpp) | 3.43.0 | blessing (public domain) | app, plugins | - |
| [ARA SDK](https://github.com/Celemony/ARA_SDK) (Celemony): ARA_API, ARA_Library | 2.3.0 (`releases/2.3.0`, 0005c532) | Apache-2.0 | ARA plugin | `ARA-SDK-LICENSE.txt`, `ARA-SDK-NOTICE.txt` |
| [clap-juce-extensions](https://github.com/free-audio/clap-juce-extensions) | 6bde1083 | MIT | CLAP plugin | `clap-juce-extensions-LICENSE.md` |
| [CLAP](https://github.com/free-audio/clap) (submodule of the above) | 1.2.7 (29ffcc27) | MIT | CLAP plugin | `CLAP-LICENSE.txt` |
| [clap-helpers](https://github.com/free-audio/clap-helpers) (submodule) | a61bcdf0 | MIT | CLAP plugin | `clap-helpers-LICENSE.txt` |

### Bundled inside JUCE 8.0.14 and compiled with it

Only the libraries the modules we link actually compile are listed (checked
against JUCE's own `LICENSE.md` dependency list and the module sources).
JUCE's LV2, AAX, ASIO, Oboe, CHOC/QuickJS and Box2D code is not built.

| Library | Version | Licence (SPDX) | Compiled into | Licence text |
|---|---|---|---|---|
| Steinberg VST3 SDK | 3.8.0 | MIT | app (hosting), plugins | `VST3-SDK-LICENSE.txt` |
| zlib (`juce_core`) | 1.3.1 | Zlib | app, plugins | `zlib-LICENSE.txt` |
| libpng (`juce_graphics`) | 1.6.37 | Libpng (libpng-2.0) | app, plugins | `libpng-LICENSE.txt` |
| IJG jpeglib (`juce_graphics`) | 9f | IJG | app, plugins | `IJG-jpeglib-README.txt` |
| HarfBuzz (`juce_graphics`) | 10.1.0 | MIT-Modern-Variant ("Old MIT") | app, plugins | `HarfBuzz-COPYING.txt` |
| SheenBidi (`juce_graphics`) | as bundled with JUCE 8.0.14 | Apache-2.0 | app, plugins | `SheenBidi-LICENSE.txt` |
| FLAC (`juce_audio_formats`) | 1.4.3 | BSD-3-Clause | app, plugins | `FLAC-LICENSE.txt` |
| libogg and libvorbis (`juce_audio_formats`) | libvorbis 1.3.7 | BSD-3-Clause | app, plugins | `Ogg-Vorbis-LICENSE.txt`, `libvorbis-COPYING.txt` |
| GLEW, Mesa, Khronos headers (`juce_opengl`) | as bundled with JUCE 8.0.14 | BSD-3-Clause, MIT | app | `GLEW-Mesa-Khronos-LICENSE.txt` |
| Apple AudioUnitSDK (macOS AU plugin only) | as bundled with JUCE 8.0.14 | Apache-2.0 | AU plugin (macOS) | `AudioUnitSDK-LICENSE.txt` |

This software is based in part on the work of the Independent JPEG Group.

VST is a registered trademark of Steinberg Media Technologies GmbH. ARA Audio
Random Access is a trademark of Celemony Software GmbH.

Test-only (not shipped): [Catch2](https://github.com/catchorg/Catch2) 3.5.3, BSL-1.0.

## The analysis engine (Python, shipped with its runtime)

| Component | License |
|---|---|
| [CPython](https://www.python.org) 3.11 (embeddable) | PSF-2.0 |
| [pedalboard](https://github.com/spotify/pedalboard) | **GPL-3.0** |
| [mutagen](https://github.com/quodlibet/mutagen) | **GPL-2.0-or-later** |
| [python-soxr](https://github.com/dofuuz/python-soxr) | LGPL-2.1-or-later |
| [certifi](https://github.com/certifi/python-certifi) | MPL-2.0 |
| librosa | ISC |
| numpy, scipy, scikit-learn, numba, llvmlite, joblib, cloudpickle, threadpoolctl, soundfile, audioread, pooch, lazy-loader, reportlab, click, colorama, decorator, idna, MarkupSafe, Jinja2, httpx, httpcore, starlette, uvicorn, websockets, python-dotenv, pycparser | BSD |
| fastapi, pydantic, pydantic-core, anyio, attrs, charset-normalizer, h11, httptools, jsonschema, mido, pyloudnorm, python-rtmidi, PyYAML, referencing, rpds-py, narwhals, platformdirs, typing-inspection, urllib3, watchfiles, cffi, pillow, pip, setuptools, wheel, annotated-types, annotated-doc | MIT (or MIT-style) |
| msgpack, packaging, requests | Apache-2.0 |
| typing_extensions | PSF-2.0 |

Optional components installed later from Settings (Demucs, CLAP, faster-whisper,
basic-pitch, ONNX Runtime and others) carry their own licenses, shown before
they install. Some optional research models are licensed for **non-commercial
use only** (CC BY-NC); they are never bundled.

## Fonts and models

| Item | License |
|---|---|
| [Space Grotesk](https://github.com/floriankarsten/space-grotesk) | SIL Open Font License 1.1 |
| [JetBrains Mono](https://github.com/JetBrains/JetBrainsMono) | SIL Open Font License 1.1 |
| `vocal_pitch.onnx` - CREPE-tiny exported from [torchcrepe](https://github.com/maxrmorrison/torchcrepe) weights | MIT |
| RoFormer network code (`roformer_net.py`), rewritten from [BS-RoFormer](https://github.com/lucidrains/BS-RoFormer) and [Music-Source-Separation-Training](https://github.com/ZFTurbo/Music-Source-Separation-Training) | MIT |
| [Mel-Band RoFormer vocals](https://huggingface.co/KimberleyJSN/melbandroformer) by Kimberley Jensen - downloaded on request, not bundled | MIT |
| [BS-RoFormer 4-stem](https://github.com/ZFTurbo/Music-Source-Separation-Training/releases/tag/v1.0.12) by ZFTurbo - downloaded on request, not bundled | MIT repository; trained on MUSDB18-HQ (non-commercial use) |
| [BS-RoFormer dereverb](https://huggingface.co/anvuew/dereverb_bs_roformer) by anvuew - downloaded on request, not bundled | GPL-3.0 |
| Khensu's own trained models (`ai_detector`, `artifact_model`, `leak_gate`, `mood_tagger`) | AGPL-3.0-or-later, as part of Khensu; see each model card for its training data |
