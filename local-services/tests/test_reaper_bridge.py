"""The Reaper Web Interface bridge: loopback only, reads, writes, routes, MCP."""
from __future__ import annotations

from typing import Any

import pytest
from fastapi.testclient import TestClient

from khensu_services import mcp_server
from khensu_services.auth import verify_token
from khensu_services.daw import reaper_bridge as rb
from khensu_services.server import app


def test_reaper_bridge_rejects_non_loopback_url():
    with pytest.raises(rb.ReaperBridgeUnavailableError):
        rb.ReaperBridge("http://192.168.1.50:8080")


def test_reaper_bridge_reads_writes_and_dry_run():
    calls: list[str] = []

    def fake_get(url: str, _timeout: float) -> str:
        cmd = url.split("/_/", 1)[1]
        calls.append(cmd)
        if cmd == "TRANSPORT":
            return "TRANSPORT\t1\t12.500\t0\t0:12.500\n"
        if cmd == "TRACK":
            return (
                "TRACK\t0\tMASTER\t0\t1.0\t0.0\n"
                "TRACK\t1\tLead Vox\t8\t0.5\t-0.25\n"
                "TRACK\t2\tKick\t16\t1.0\t0.0\n"
            )
        return ""

    bridge = rb.ReaperBridge("http://127.0.0.1:8080", http_get=fake_get)
    st = bridge.status()
    assert st["connected"] is True and st["transport"]["playing"] is True
    assert st["transport"]["position_sec"] == pytest.approx(12.5)

    tracks = bridge.mixer_list()
    assert len(tracks) == 3
    assert tracks[1]["name"] == "Lead Vox" and tracks[1]["mute"] is True
    assert tracks[2]["name"] == "Kick" and tracks[2]["solo"] is True

    # dry_run sends no HTTP request
    before = len(calls)
    dry = bridge.mixer_set(1, volume_db=-3.0, pan=0.1, mute=False, dry_run=True)
    assert dry["dry_run"] is True and len(calls) == before

    # live write sends Reaper SET/TRACK command
    bridge.mixer_set(1, pan=0.2, mute=False, dry_run=False)
    assert "SET/TRACK/1/PAN/0.2000;SET/TRACK/1/MUTE/0" in calls[-1]

    bridge.transport("seek", position_sec=30.0, dry_run=False)
    assert "SET/POS/30.000" in calls
    bridge.undo(dry_run=False)
    assert "40029" in calls


def test_reaper_routes_and_mcp():
    def fake_get(url: str, _t: float) -> str:
        cmd = url.split("/_/", 1)[1]
        if cmd == "TRANSPORT":
            return "TRANSPORT\t0\t0.000\t0\t0:00.000\n"
        if cmd == "TRACK":
            return "TRACK\t0\tMASTER\t0\t1.0\t0.0\n"
        return ""

    rb.set_reaper_bridge_factory(lambda: rb.ReaperBridge("http://127.0.0.1:8080", http_get=fake_get))
    saved_overrides = dict(app.dependency_overrides)
    app.dependency_overrides[verify_token] = lambda: None
    try:
        http = TestClient(app)

        def _transport(method: str, url: str, headers: dict, body: Any):
            path = url.replace("http://127.0.0.1:47239", "")
            r = http.request(method, path, json=body)
            return r.status_code, r.json()

        client = mcp_server.KhensuClient(token_reader=lambda: "tok", transport=_transport)
        assert mcp_server.tool_reaper_status(client)["connected"] is True
        assert len(mcp_server.tool_reaper_mixer(client)["tracks"]) == 1
        assert mcp_server.tool_reaper_set_track(client, 0, volume_db=-1.0, dry_run=True)["result"]["dry_run"] is True
        assert mcp_server.tool_reaper_transport(client, "play", dry_run=True)["result"]["dry_run"] is True
        assert mcp_server.tool_reaper_undo(client, dry_run=True)["result"]["dry_run"] is True
    finally:
        rb.set_reaper_bridge_factory(None)
        app.dependency_overrides.clear()
        app.dependency_overrides.update(saved_overrides)
