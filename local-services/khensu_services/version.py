"""Single source of truth for the local-service version.

Bump SERVICE_VERSION whenever a route is added/removed or a response model
changes shape. The desktop app compares this value (via /health) against the
version its HttpServiceBridge was built for; a mismatch means a stale service
process is still bound to the port and must be respawned — the root cause of
"Could not reach /analyze/…" panels (spec §0).
"""

SERVICE_VERSION = "0.2.122"  # 0.2.122: /dereverb job; 0.2.120: /separate roformer_model is mel_roformer or bs_roformer_4stem (bs_roformer is gone). 0.2.121: /embeddings/similar says how close the mix is to the references as a set; 0.2.119: the saved autopilot level alone allows DAW writes (/daw/approval and approval_key removed), release notes grouped by kind of work; 0.2.118: separation and renders in worker processes, emotional arc without per-window mood tags; 0.2.117: deep analysis names its last four steps as stages; 0.2.116: /analyze/tuning_reference confidence and stable_pitch; 0.2.115: KHENSU_DATA_DIR, the autopilot level as an enforced limit (/daw/approval), an update check that never downloads (/updates/download with progress), the warm-start gate off the job-control routes; 0.2.114: the deep job names each step after its base pass; 0.2.113: /daw/autopilot/run plans under a plan_id and typed results; FL bridge batch, meters and paged replies; screen control on Windows.

# sha256 of resources/api/openapi.json (LF) that SERVICE_VERSION describes.
# scripts/check_doc_drift.py fails when the schema changes without a version
# bump, and prints the value to put here.
SCHEMA_SHA256 = "7cc7747029059396952f511dd0e9762f5085df60bf7afd2770ca225bb844e1f9"
