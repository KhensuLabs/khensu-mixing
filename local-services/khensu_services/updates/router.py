"""HTTP surface of the release check and the installer download (see
updates/checker.py and updates/downloader.py)."""
from __future__ import annotations

from typing import Literal

from fastapi import APIRouter, Query

from khensu_services.common.api_models import RequestModel, ResponseModel
from khensu_services.common.errors import conflict
from khensu_services.common.executors import run_io_blocking
from khensu_services.updates import downloader
from khensu_services.updates.checker import check_for_update, last_known_installer

router = APIRouter()

_VERSION = r"^v?\d+\.\d+\.\d+(?:-[0-9A-Za-z.-]+)?(?:\+[0-9A-Za-z.-]+)?$"
DownloadState = Literal["none", "downloading", "ready", "failed"]


class UpdateChangeItem(ResponseModel):
    lead: str = ""      # the bold lead-in of a bullet ("Safer to open"), if it has one
    text: str


class UpdateChangeSection(ResponseModel):
    title: str = ""     # the heading the bullets sat under; empty when the notes have none
    items: list[UpdateChangeItem]


class UpdateRelease(ResponseModel):
    """One release newer than the running version, with its notes in brief."""
    version: str
    name: str = ""
    published_at: str = ""          # YYYY-MM-DD
    url: str = ""
    summary: str = ""               # the notes' opening paragraph
    sections: list[UpdateChangeSection]
    more: int = 0                   # bullets left out to keep the list short


class UpdateCheckResponse(ResponseModel):
    status: Literal["disabled", "update_available", "up_to_date", "unavailable"]
    current_version: str
    latest_version: str | None = None
    release_name: str | None = None
    published_at: str | None = None
    # Every release newer than current_version, newest first.
    changes: list[UpdateRelease] = []
    url: str | None = None
    download_url: str | None = None  # the release's installer for this OS (https), when it has one
    download_size: int | None = None
    # False when the release publishes no SHA-256 for the installer: the app
    # then offers the release page instead of downloading (AUD-SEC-001).
    download_verifiable: bool = False
    # A download the user started (POST /updates/download). The check itself
    # never starts one.
    download_state: DownloadState = "none"
    downloaded_bytes: int = 0
    download_total: int | None = None
    download_reason: str | None = None
    installer_path: str | None = None
    checked_at: float | None = None
    from_cache: bool = False


class UpdateDownloadRequest(RequestModel):
    # The version the notice showed. The URL and digest come from the last
    # check's record, never from the request.
    version: str


class UpdateDownloadResponse(ResponseModel):
    version: str
    state: DownloadState
    downloaded_bytes: int = 0
    total_bytes: int | None = None
    installer_path: str | None = None   # the verified installer once state is "ready"
    reason: str | None = None


def _download_reply(version: str, st: dict) -> UpdateDownloadResponse:
    return UpdateDownloadResponse(
        version=version, state=st["state"], downloaded_bytes=int(st.get("downloaded_bytes") or 0),
        total_bytes=st.get("total_bytes"), installer_path=st.get("installer_path"), reason=st.get("reason"))


@router.get("/updates/check", response_model=UpdateCheckResponse, response_model_exclude_unset=True)
async def updates_check(
    current_version: str = Query(..., pattern=_VERSION, max_length=64),
    force: bool = False,
) -> UpdateCheckResponse:
    # A network round trip: off the event loop, on the I/O pool (SVC-04) so
    # a slow server never holds a DSP worker or an LLM-provider slot.
    result = await run_io_blocking(check_for_update, current_version, force=force)
    return UpdateCheckResponse(**result)


@router.post("/updates/download", response_model=UpdateDownloadResponse, response_model_exclude_unset=True)
async def updates_download(req: UpdateDownloadRequest) -> UpdateDownloadResponse:
    """Start downloading the installer of the release the last check found.
    Only ever called for the user's "Install now"."""
    version = req.version.lstrip("vV")

    def start() -> dict | None:
        known = last_known_installer()
        if known["version"] != version or not isinstance(known["url"], str) or not known["url"]:
            return None
        return downloader.start(version, known["url"], known["sha256"] if isinstance(known["sha256"], str) else None,
                                known["size"] if isinstance(known["size"], int) else None)

    st = await run_io_blocking(start)
    if st is None:
        conflict(f"Version {version} is not the release the last update check found. Check for updates again.")
    return _download_reply(version, st)


@router.get("/updates/download", response_model=UpdateDownloadResponse, response_model_exclude_unset=True)
async def updates_download_status(
    version: str = Query(..., pattern=_VERSION, max_length=64),
) -> UpdateDownloadResponse:
    """Progress of the download (bytes so far and in all), or its result."""
    version = version.lstrip("vV")
    return _download_reply(version, await run_io_blocking(downloader.status, version))


@router.post("/updates/download/cancel", response_model=UpdateDownloadResponse, response_model_exclude_unset=True)
async def updates_download_cancel(req: UpdateDownloadRequest) -> UpdateDownloadResponse:
    """Stop the running download; the partial file is removed."""
    version = req.version.lstrip("vV")

    def stop() -> dict:
        downloader.cancel()
        downloader.wait(5.0)
        return downloader.status(version)

    return _download_reply(version, await run_io_blocking(stop))
