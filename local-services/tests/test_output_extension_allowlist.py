"""Every file type a writer produces must pass the global output-path check.

The global allowlist (common/output_paths) is a second fence behind each
writer's own one. 1d6cf770 added it without ``.khensu``, so both session
bundle exports answered 403 for every path."""
from __future__ import annotations

import pytest

from khensu_services.analysis.router_artifacts_scan import _WAV_EXTS
from khensu_services.collab import bundle
from khensu_services.common.midi_io import MIDI_EXTENSIONS
from khensu_services.common.output_paths import validate_output_path
from khensu_services.report.router import _HTML_EXTS, _PDF_EXTS

_WRITER_EXTS = sorted({bundle.BUNDLE_EXT, ".json", ".mid", ".txt", *_WAV_EXTS, *_HTML_EXTS,
                       *_PDF_EXTS, *MIDI_EXTENSIONS})


@pytest.mark.parametrize("ext", _WRITER_EXTS)
def test_a_type_some_writer_produces_is_an_allowed_output(ext, tmp_path):
    out = tmp_path / f"out{ext}"
    source = tmp_path / "mix.wav"     # its folder is an allowed root
    assert validate_output_path(str(out), str(source)) == out.resolve()
