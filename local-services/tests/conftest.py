"""Pytest fixtures for the khensu-services test suite.

Auth bypass: use FastAPI's dependency_overrides so verify_token is replaced
at the framework level — no runtime environment checks baked into production code.
"""
import sys
from pathlib import Path

# AQ-09: make `launch_service` (local-services/launch_service.py) importable no
# matter which directory pytest was invoked from. `python -m pytest` only puts
# the current working directory on sys.path, so `from launch_service import ...`
# used to work from local-services/ but fail on a repository-root collection.
# This resolves the module by the test tree's own fixed location instead.
_SERVICE_ROOT = Path(__file__).resolve().parent.parent
if str(_SERVICE_ROOT) not in sys.path:
    sys.path.insert(0, str(_SERVICE_ROOT))

import os

# The service's TrustedHostMiddleware admits only loopback names (AUDIT-073);
# Starlette's TestClient addresses the app as "testserver". Set before the
# server module is imported, which is when the allowlist is read.
os.environ.setdefault("KHENSU_TRUSTED_HOSTS", "testserver")
# AUD-DB-001: the suite never runs in the user's profile. Every path the
# service derives from its config dir (khensu.db, token, caches, updates,
# taste model, multitrack renders) goes to a throwaway folder instead. Set
# before the server module is imported; xdist workers inherit it from the
# controller. A caller (verify_all.ps1, CI) may pass its own folder.
if not os.environ.get("KHENSU_DATA_DIR", "").strip():
    import tempfile as _tempfile

    os.environ["KHENSU_DATA_DIR"] = _tempfile.mkdtemp(prefix="khensu-pytest-data-")
    os.environ["KHENSU_DATA_DIR_AUTO"] = "1"
# NEW-9: the CLAP genre probe runs only where CLAP and its checkpoint are
# installed. Off for the suite so genre results don't depend on the machine;
# tests/test_genre_probe.py turns it back on where it needs it.
os.environ.setdefault("KHENSU_DISABLE_GENRE_PROBE", "1")
# Separation and renders run in the test process, where a test can replace
# their steps; tests/test_worker_process.py turns the worker process on.
os.environ.setdefault("KHENSU_WORKER_PROCESS", "0")
# numba caches librosa's compiled kernels beside librosa in site-packages, and
# its cache is not safe for concurrent writers: four xdist workers compiling
# peak_pick at once left four .nbc variants, and every later load of them
# crashed the process with an access violation (the self-hosted CI's fresh
# venv, 2026-11-23). Each test process caches in its own directory instead,
# set before anything imports numba (per process id: xdist names its workers
# only after conftest has loaded). Directories over a day old are pruned. An
# explicit NUMBA_CACHE_DIR still wins; one this conftest set (marked, and
# inherited by the xdist workers from the controller) is replaced per process.
if "NUMBA_CACHE_DIR" not in os.environ or os.environ.get("KHENSU_NUMBA_CACHE_AUTO") == "1":
    os.environ["KHENSU_NUMBA_CACHE_AUTO"] = "1"
    import shutil
    import tempfile
    import time

    _numba_root = Path(tempfile.gettempdir()) / "khensu-numba-cache"
    try:
        for _old in _numba_root.iterdir():
            if time.time() - _old.stat().st_mtime > 86400:
                shutil.rmtree(_old, ignore_errors=True)
    except OSError:
        pass
    os.environ["NUMBA_CACHE_DIR"] = str(_numba_root / f"pid{os.getpid()}")

import pytest  # noqa: E402
from fastapi.testclient import TestClient  # noqa: E402


def _pid_alive(pid: int) -> bool:
    if pid <= 0 or pid == os.getpid():
        return False
    if sys.platform == "win32":
        import ctypes

        k32 = ctypes.windll.kernel32
        handle = k32.OpenProcess(0x1000, False, pid)  # PROCESS_QUERY_LIMITED_INFORMATION
        if not handle:
            return False
        code = ctypes.c_ulong()
        ok = k32.GetExitCodeProcess(handle, ctypes.byref(code))
        k32.CloseHandle(handle)
        return bool(ok) and code.value == 259  # STILL_ACTIVE
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    return True


def pytest_configure(config):
    """Refuse to share a --basetemp with a running pytest: pytest wipes the
    basetemp when a run starts, deleting the other run's files mid-test."""
    if hasattr(config, "workerinput"):  # xdist worker: the controller holds the lock
        return
    basetemp = config.getoption("basetemp", None)
    if not basetemp:
        return
    lock = Path(str(basetemp)).resolve().with_name(Path(str(basetemp)).name + ".lock")
    try:
        other = int(lock.read_text(encoding="ascii").strip() or 0)
    except (OSError, ValueError):
        other = 0
    if _pid_alive(other):
        pytest.exit(f"--basetemp {basetemp} is in use by pytest pid {other}; give this run its "
                    f"own, e.g. --basetemp=.pytest_tmp_{os.getpid()}", returncode=4)
    try:
        lock.write_text(str(os.getpid()), encoding="ascii")
        config._khensu_basetemp_lock = lock
    except OSError:
        pass


def pytest_sessionstart(session):
    """AUD-DB-001: stop before the first test if the service would resolve its
    data under the real per-user folder."""
    from khensu_services.common import config as _config

    resolved = _config.config_dir().resolve()
    real = _config.default_config_dir().resolve()
    if resolved == real or real in resolved.parents:
        pytest.exit(f"the test suite would write to the real profile ({resolved}); "
                    f"KHENSU_DATA_DIR must point somewhere else", returncode=4)


def pytest_unconfigure(config):
    # The throwaway data folder this run made for itself (never a caller's).
    if os.environ.get("KHENSU_DATA_DIR_AUTO") == "1" and not hasattr(config, "workerinput"):
        import shutil as _shutil

        _shutil.rmtree(os.environ.get("KHENSU_DATA_DIR", ""), ignore_errors=True)
    lock = getattr(config, "_khensu_basetemp_lock", None)
    if lock is not None:
        try:
            if lock.read_text(encoding="ascii").strip() == str(os.getpid()):
                lock.unlink()
        except OSError:
            pass
from khensu_services.server import app  # noqa: E402
from khensu_services.auth import verify_token
from khensu_services.common import api_models as _api_models

# Response models reject keys they do not declare while tests run, so a model
# can't fall behind the dict its endpoint returns (production keeps them).
_api_models.STRICT_EXTRA = True

# This is the intentionally small, hermetic edit/test shard. The complete
# suite remains the default pre-PR gate; tests outside this list are classified
# as `full` so the quick command cannot silently grow into the whole suite.
_QUICK_TEST_MODULES = frozenset(
    {
        "test_analysis_request_limits.py",
        "test_analyze_models.py",
        "test_channel_layout.py",
        "test_credential_protector.py",
        "test_db_unify.py",
        "test_evidence_graph.py",
        "test_genre_schema.py",
        "test_integrity_checker.py",
        "test_key.py",
        "test_model_manifest.py",
        "test_online_gate.py",
        "test_quick_stats.py",
        "test_render_finite_guards.py",
        "test_render_output_safety.py",
        "test_render_validator.py",
        "test_server_health.py",
        "test_surround_validation.py",
        "test_training_provenance.py",
    }
)


def pytest_collection_modifyitems(items):
    """Give every test an explicit quick/full classification.

    The full-module list is deliberately small and named: adding a new
    heavyweight integration test requires an intentional classification rather
    than silently making the quick command slower.
    """
    for item in items:
        if item.fspath.basename in _QUICK_TEST_MODULES:
            item.add_marker("quick")
        else:
            item.add_marker("full")


@pytest.fixture(autouse=True)
def bypass_auth():
    """Replace verify_token with a no-op for every test in this suite."""
    app.dependency_overrides[verify_token] = lambda: None
    yield
    app.dependency_overrides.clear()


@pytest.fixture(autouse=True)
def no_model_downloads(monkeypatch):
    """No test fetches a RoFormer checkpoint (200-900 MB): one that reaches the
    download code by accident fails instead (2026-12-18)."""
    from khensu_services.analysis import roformer

    def refuse():
        raise roformer.RoformerError("a test tried to download a model")

    monkeypatch.setattr(roformer, "_http_client", refuse)


@pytest.fixture(autouse=True)
def isolated_analysis_cache(tmp_path_factory, monkeypatch):
    """CE-PLT-2: every test gets its own (lazily created) persistent analysis
    cache directory and empty in-memory analyze caches, so a result one test
    produced - possibly from a mocked analyzer - is never served to another.
    Tests of the cache itself use the same directory through the env var."""
    import uuid

    root = tmp_path_factory.getbasetemp() / "analysis_cache" / uuid.uuid4().hex
    monkeypatch.setenv("KHENSU_ANALYSIS_CACHE_DIR", str(root))
    try:
        from khensu_services.analysis import router_audio as _ra
        _ra._analysis_cache.clear()
        _ra._extended_cache.clear()
    except Exception:
        pass
    yield root


@pytest.fixture(autouse=True)
def no_release_feed(monkeypatch):
    """AUD-DB-001: no test asks GitHub for the latest release or downloads an
    installer by accident (one did: 139 MB into the config dir on every run).
    A test of the update flow names its own feed and stubs the fetch."""
    try:
        from khensu_services.updates import checker, downloader
        monkeypatch.setattr(checker, "DEFAULT_RELEASES_URL", None)

        def no_socket():
            raise RuntimeError("a test tried to download an installer without stubbing downloader._client")
        monkeypatch.setattr(downloader, "_client", no_socket)
    except Exception:
        pass


@pytest.fixture(autouse=True)
def watermark_gate_closed(request, monkeypatch):
    """Keep the AudioSeal/WavMark tiers off for every test so the suite is
    hermetic and fast — otherwise, on a machine that has pre-cached the weights,
    `gate_open()` auto-opens and every artifacts scan loads + runs both models
    (a ~15x slowdown). Tests that exercise the tiers monkeypatch `_model`/
    `_detector` directly; a test needing the real gate marks itself
    `@pytest.mark.watermark_gate_real`."""
    if request.node.get_closest_marker("watermark_gate_real"):
        return
    try:
        from khensu_services.analysis.artifacts import watermark_precache as wp
        monkeypatch.setattr(wp, "gate_open", lambda model_key: False)
    except Exception:
        pass


@pytest.fixture
def tmp_output_root(tmp_path, monkeypatch):
    """Add this test's tmp_path to the allowed output roots.

    The process cwd is not an allowed root (common/output_paths.py), and
    pytest's ``--basetemp`` lives under local-services/ — outside home/temp
    on a machine whose checkout isn't under the user profile. Endpoints that
    write with no source file (``/report``, ``/report/pdf``, storyboard) use
    this instead of silently relying on cwd."""
    from khensu_services.common import output_paths
    original = output_paths.allowed_output_roots
    root = tmp_path.resolve()
    monkeypatch.setattr(output_paths, "allowed_output_roots",
                        lambda source_path=None: [*original(source_path), root])
    return root


@pytest.fixture
def client():
    """A TestClient with auth already bypassed via the autouse fixture above."""
    return TestClient(app)
