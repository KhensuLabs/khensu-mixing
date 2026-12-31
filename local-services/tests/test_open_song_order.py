"""AUD-PERF-001: what made opening a song slow, kept from coming back."""
import threading

import numpy as np
import pytest

from khensu_services.analysis import _shared_analysis as sa


@pytest.mark.parametrize("shape,width", [((40, 200), 31), ((1025, 90), 31), ((7, 33), 9), ((3, 5), 3), ((4, 6), 1)])
@pytest.mark.parametrize("axis", [0, 1])
def test_median_filter_axis_is_scipys_bit_for_bit(shape, width, axis, monkeypatch):
    from scipy.ndimage import median_filter
    monkeypatch.setattr(sa, "_MEDIAN_BLOCK", 500)        # several blocks
    S = np.abs(np.random.default_rng(1).normal(size=shape)).astype(np.float32)
    S[S < 0.2] = 0.0                                     # ties
    width = sa._odd_at_most(shape[axis], width)
    size = (width, 1) if axis == 0 else (1, width)
    got = sa.median_filter_axis(S, width, axis=axis)
    assert got.dtype == S.dtype
    assert np.array_equal(got, median_filter(S, size=size, mode="reflect"))


@pytest.mark.parametrize("margin", [1.0, 2.0])
@pytest.mark.parametrize("mask", [False, True])
def test_hpss_is_librosas_bit_for_bit(margin, mask):
    import librosa
    y = np.random.default_rng(2).normal(size=60_000).astype(np.float32)
    y[:15_000] = 0.0
    D = librosa.stft(y, n_fft=2048)
    for S in (D, np.abs(D)):
        ours = sa.hpss(S, margin=margin, mask=mask)
        theirs = librosa.decompose.hpss(S, margin=margin, mask=mask)
        assert all(np.array_equal(a, b) for a, b in zip(ours, theirs))


def test_genre_features_start_beside_the_dsp_stages(monkeypatch):
    from khensu_services.analysis.learned import genre_probe as gp
    started, release = threading.Event(), threading.Event()
    threads = []

    def _features(path):
        threads.append(threading.get_ident())
        started.set()
        assert release.wait(10)
        return np.ones(3)
    monkeypatch.setattr(gp, "available", lambda: True)
    monkeypatch.setattr(gp, "features_for_file", _features)
    ahead = gp.start_ahead("song.wav")
    assert started.wait(10)                 # running while this thread goes on
    release.set()
    ahead.settle()
    assert threads and threads[0] != threading.get_ident()


def test_a_full_pool_is_not_waited_on(monkeypatch):
    from concurrent.futures import Future

    from khensu_services.analysis.learned import genre_probe as gp
    queued: Future = Future()               # no worker ever takes it
    gp.Ahead(queued).settle()
    assert queued.cancelled()
    monkeypatch.setattr(gp, "available", lambda: False)
    gp.start_ahead("song.wav").settle()     # nothing to run: nothing to wait for


def test_a_failed_head_start_is_left_to_the_stage_that_needs_it():
    from concurrent.futures import Future

    from khensu_services.analysis.learned import genre_probe as gp
    failed: Future = Future()
    failed.set_running_or_notify_cancel()
    failed.set_exception(RuntimeError("no model"))
    gp.Ahead(failed).settle()


def test_a_slow_model_load_says_it_is_still_going_within_a_limit(monkeypatch):
    """The desktop gives a job up after 120 s without news; on a busy disk the
    load took longer. A stuck one falls silent after WAIT_STEPS."""
    from concurrent.futures import Future

    from khensu_services.analysis.learned import genre_probe as gp
    monkeypatch.setattr(gp, "WAIT_STEP_S", 0.01)
    monkeypatch.setattr(gp, "WAIT_STEPS", 3)
    slow: Future = Future()
    slow.set_running_or_notify_cancel()
    heard = []

    def _waiting(n):
        heard.append(n)
        if n == 3:
            threading.Timer(0.05, slow.set_result, [None]).start()
    gp.Ahead(slow).settle(_waiting)
    assert heard == [1, 2, 3] and slow.done()


def test_the_wait_is_shorter_than_the_desktops_stall_limit():
    from khensu_services.analysis.learned import genre_probe as gp
    assert gp.WAIT_STEP_S <= 60


def test_both_learned_and_dsp_stacks_are_imported_before_either_runs():
    import sys

    from khensu_services import server
    server._import_heavy_stacks()
    assert "sklearn" in sys.modules
