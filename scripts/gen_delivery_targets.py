#!/usr/bin/env python3
"""Generate the C++ copy of the delivery / platform target table (DT-1).

The rows live once, in ``resources/targets/delivery_targets.json``; the
service loads that file (``analysis/delivery_targets.py``). This writes the
same rows to ``shared-core/include/khensu/targets/DeliveryTargetsTable.h``,
which ``khensu/targets/PlatformTargets.h`` reads, so the desktop's platform
preview and the service can no longer disagree.

    python scripts/gen_delivery_targets.py            # write
    python scripts/gen_delivery_targets.py --check    # exit 1 when stale (doc drift)
"""
from __future__ import annotations

import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DATA = ROOT / "resources" / "targets" / "delivery_targets.json"
OUT = ROOT / "shared-core" / "include" / "khensu" / "targets" / "DeliveryTargetsTable.h"


def _str(v: str) -> str:
    if not v.isascii():
        raise ValueError(f"non-ASCII text in delivery_targets.json: {v!r} (keep C++ literals ASCII)")
    return json.dumps(v)   # a JSON string literal is a valid C++ narrow literal for ASCII text


def _float(v: float) -> str:
    text = repr(float(v))
    return (text if ("." in text or "e" in text) else text + ".0") + "f"


def _opt(v: float | None) -> str:
    return "std::nullopt" if v is None else f"std::optional<float>{{{_float(v)}}}"


def _bool(v: bool) -> str:
    return "true" if v else "false"


def render() -> str:
    doc = json.loads(DATA.read_text(encoding="utf-8"))
    lines = [
        "#pragma once",
        "// Generated from resources/targets/delivery_targets.json by scripts/gen_delivery_targets.py (DT-1).",
        "// Do not edit: change the JSON and rerun the script; check_doc_drift.py fails when this is stale.",
        "// clang-format off",
        "#include <cstddef>",
        "#include <optional>",
        "",
        "namespace khensu::delivery {",
        "",
        "struct DeliveryTargetRow {",
        "    const char* id;",
        "    const char* name;",
        "    const char* category;",
        "    const char* measurement; ///< \"as_delivered\" or \"mono\"",
        "    float lufsIntegrated;",
        "    std::optional<float> integratedToleranceLu; ///< nullopt = advisory (normalised on playback)",
        "    float truePeakDbtp;",
        "    std::optional<float> lraMax;",
        "    std::optional<float> shortTermMaxLufs;",
        "    std::optional<float> plrMinDb;               ///< advisory, judged with hysteresis",
        "    std::optional<float> lowEndCorrelationFloor; ///< advisory, judged with hysteresis",
        "    bool hasPlayback; ///< a streaming platform that normalises on playback",
        "    bool turnsUp;     ///< quieter tracks are turned up at all",
        "    bool peakCapped;  ///< upward gain stops at the true-peak ceiling",
        "    bool limited;     ///< upward gain goes through the platform's limiter",
        "};",
        "",
        f"inline constexpr float kHysteresisSeconds = {_float(doc['hysteresis_seconds'])};",
        f"inline constexpr float kLowEndCutoffHz = {_float(doc['low_end_cutoff_hz'])};",
        "",
        "inline constexpr DeliveryTargetRow kDeliveryTargets[] = {",
    ]
    for r in doc["targets"]:
        pb = r["playback"] or {}
        lines.append(
            "    {"
            f"{_str(r['id'])}, {_str(r['name'])}, {_str(r['category'])}, {_str(r['measurement'])}, "
            f"{_float(r['lufs_integrated'])}, {_opt(r['integrated_tolerance_lu'])}, "
            f"{_float(r['true_peak_dbtp'])}, {_opt(r['lra_max'])}, {_opt(r['short_term_max_lufs'])}, "
            f"{_opt(r['plr_min_db'])}, {_opt(r['low_end_correlation_floor'])}, "
            f"{_bool(r['playback'] is not None)}, {_bool(pb.get('turns_up', False))}, "
            f"{_bool(pb.get('peak_capped', False))}, {_bool(pb.get('limited', False))}"
            "},"
        )
    lines += [
        "};",
        "",
        "inline constexpr std::size_t kDeliveryTargetCount = sizeof(kDeliveryTargets) / sizeof(kDeliveryTargets[0]);",
        "",
        "} // namespace khensu::delivery",
        "// clang-format on",
        "",
    ]
    return "\n".join(lines)


def main() -> int:
    text = render()
    if "--check" in sys.argv:
        current = OUT.read_text(encoding="utf-8") if OUT.exists() else ""
        if current != text:
            print(f"{OUT.relative_to(ROOT)} is stale - run `python scripts/gen_delivery_targets.py`.")
            return 1
        print("delivery targets: up to date")
        return 0
    OUT.write_bytes(text.encode("utf-8"))
    print(f"wrote {OUT.relative_to(ROOT)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
