"""Multi-model LLM provider abstraction.

Every mastering/mixing decision used to go through a single hardcoded
Anthropic client (see llm_config.py's original make_claude_client), with no
way to route different tasks to different models or add another vendor
without editing every call site. This module defines one interface —
structured (tool-use / function-calling, schema-guaranteed) and free-text
generation — with adapters for Anthropic, Gemini, and any OpenAI-compatible
API (DeepSeek, Kimi/Moonshot, a local vLLM/Ollama-with-OpenAI-shim server,
etc).

Routing is controlled by environment variables so operators can assign a
cheap/fast model to low-stakes tasks (chat banter) and a stronger model to
high-stakes ones (mastering-affecting chain generation) without code changes:

    KHENSU_LLM_PROVIDER                default provider for every purpose
    KHENSU_LLM_PROVIDER_<PURPOSE>      override for one purpose
                                        (PURPOSE in {EXPLAIN, CHAT, MIXER_CHAIN})

Provider names: "auto" (default: a local model first, CE-AG-2), "local" (local
only), "anthropic", "gemini", "openai" / "openai_compatible", "deepseek",
"kimi" / "moonshot", and the local ones: "llamacpp_server", "ollama",
"lmstudio", "local_server" (llm.local_url) and "llamacpp" (in-process GGUF).
"""
from __future__ import annotations

import logging
import os
import time
from abc import ABC, abstractmethod
from dataclasses import dataclass
from contextlib import contextmanager
import threading

_log = logging.getLogger(__name__)

# ---------------------------------------------------------------------------
# Provider backoff (audit ARCH-01 remainder): a provider that's actively
# failing (rate-limited, outage, bad key) previously got hit again on every
# single request with no cooldown, burning retries/latency/quota for calls
# almost certain to fail the same way. Exponential backoff, capped at 60s,
# reset on the next success.
# ---------------------------------------------------------------------------
_backoff_lock = threading.Lock()
_backoff_state: dict[str, tuple[int, float]] = {}  # name -> (consecutive_failures, retry_after_monotonic)
_BACKOFF_CAP_SEC = 60.0


def _record_provider_failure(name: str) -> None:
    with _backoff_lock:
        count, _ = _backoff_state.get(name, (0, 0.0))
        count += 1
        delay = min(_BACKOFF_CAP_SEC, float(2 ** min(count, 6)))
        _backoff_state[name] = (count, time.monotonic() + delay)


def _record_provider_success(name: str) -> None:
    with _backoff_lock:
        _backoff_state.pop(name, None)


# ---------------------------------------------------------------------------
# Daily token budget (audit ARCH-01 remainder): nothing previously bounded
# how many tokens a runaway loop (or a client bug retrying rapidly) could
# request from a paid cloud LLM in a day. Tracks *requested* max_tokens
# cumulatively per provider over a rolling 24h window (a conservative upper
# bound on actual usage, not exact spend — providers don't uniformly expose
# real token counts in every response shape this module handles) and refuses
# further calls once a configurable cap is hit. 0/unset disables the budget
# entirely (opt-in, since a hard default could silently break an existing
# workflow with no configured limit in mind).
# ---------------------------------------------------------------------------
_budget_lock = threading.Lock()
_budget_window_start: dict[str, float] = {}
_budget_used_tokens: dict[str, int] = {}
_budget_used_usd: dict[str, float] = {}
_BUDGET_WINDOW_SEC = 24 * 3600

# Approximate per-1K-token OUTPUT list prices (USD) as of authoring — the
# dominant cost for generation, and a conservative basis since a request's
# max_tokens caps generated tokens (input tokens, cheaper, aren't known at
# reservation time). Operators on a negotiated contract should adjust these;
# unknown models fall back to a deliberately high default so an unpriced model
# can't slip under a cost cap. Denominating the budget in dollars (rather than
# a raw token count) is the ARCH-01 "real dollar-cost budget" upgrade.
_MODEL_OUTPUT_USD_PER_1K = {
    "claude-haiku-4-5-20251001": 0.004,
    "claude-sonnet-5": 0.015,
    "claude-opus-4-8": 0.075,
    "gemini-2.0-flash": 0.0004,
    "gemini-1.5-pro": 0.005,
    "deepseek-chat": 0.0011,
    "moonshot-v1-8k": 0.012,
}
_DEFAULT_OUTPUT_USD_PER_1K = 0.05


def estimate_cost_usd(model: str, max_tokens: int) -> float:
    """Conservative USD cost estimate for one call: max_tokens at the model's
    output price (unknown models use a high default)."""
    price = _MODEL_OUTPUT_USD_PER_1K.get(model, _DEFAULT_OUTPUT_USD_PER_1K)
    return max(0, max_tokens) / 1000.0 * price


def _daily_token_budget() -> int:
    raw = os.environ.get("KHENSU_LLM_DAILY_TOKEN_BUDGET", "").strip()
    try:
        return max(0, int(raw)) if raw else 0
    except ValueError:
        return 0


def _daily_cost_budget_usd() -> float:
    raw = os.environ.get("KHENSU_LLM_DAILY_COST_BUDGET_USD", "").strip()
    try:
        return max(0.0, float(raw)) if raw else 0.0
    except ValueError:
        return 0.0


def _reset_budget_window_if_stale(name: str, now: float) -> None:
    start = _budget_window_start.get(name)
    if start is None or now - start >= _BUDGET_WINDOW_SEC:
        _budget_window_start[name] = now
        _budget_used_tokens[name] = 0
        _budget_used_usd[name] = 0.0


def daily_budget_remaining(name: str) -> int | None:
    """Tokens left in the current rolling 24h window for `name`, or None if
    no budget is configured (unbounded)."""
    cap = _daily_token_budget()
    if cap <= 0:
        return None
    with _budget_lock:
        _reset_budget_window_if_stale(name, time.monotonic())
        return max(0, cap - _budget_used_tokens.get(name, 0))


def daily_cost_remaining_usd(name: str) -> float | None:
    """USD left in the current rolling 24h window for `name`, or None if no
    cost budget is configured (unbounded)."""
    cap = _daily_cost_budget_usd()
    if cap <= 0:
        return None
    with _budget_lock:
        _reset_budget_window_if_stale(name, time.monotonic())
        return max(0.0, cap - _budget_used_usd.get(name, 0.0))


def record_token_usage(name: str, tokens: int) -> None:
    if tokens <= 0:
        return
    with _budget_lock:
        _reset_budget_window_if_stale(name, time.monotonic())
        _budget_used_tokens[name] = _budget_used_tokens.get(name, 0) + tokens


def record_cost_usd(name: str, cost_usd: float) -> None:
    if cost_usd <= 0:
        return
    with _budget_lock:
        _reset_budget_window_if_stale(name, time.monotonic())
        _budget_used_usd[name] = _budget_used_usd.get(name, 0.0) + cost_usd


def budget_snapshot() -> dict:
    """Per-provider token/cost usage in the current window, for the diagnostics
    view (ARCH-01). Empty dict when nothing has been spent yet."""
    with _budget_lock:
        names = set(_budget_used_tokens) | set(_budget_used_usd)
        return {
            name: {
                "tokens_used": _budget_used_tokens.get(name, 0),
                "usd_used": round(_budget_used_usd.get(name, 0.0), 6),
            }
            for name in sorted(names)
        }


def clear_token_budget_for_testing() -> None:
    with _budget_lock:
        _budget_window_start.clear()
        _budget_used_tokens.clear()
        _budget_used_usd.clear()


def _check_and_reserve_budget(name: str, max_tokens: int, model: str = "") -> None:
    """Raises ProviderUnavailable if the daily token OR dollar-cost budget for
    `name` is exhausted; otherwise reserves this call's ceiling against both up
    front (the requested max_tokens, and its estimated USD cost at the model's
    price — conservative by design, actual usage is usually lower)."""
    token_remaining = daily_budget_remaining(name)
    if token_remaining is not None and token_remaining <= 0:
        from khensu_services.common.security_log import KIND_LLM_BUDGET_EXHAUSTED, record_event
        record_event(KIND_LLM_BUDGET_EXHAUSTED, f"provider={name} (token budget)")
        raise ProviderUnavailable(
            f"{name}: daily token budget exhausted — try again after the 24h window resets "
            "or raise KHENSU_LLM_DAILY_TOKEN_BUDGET."
        )
    cost_remaining = daily_cost_remaining_usd(name)
    if cost_remaining is not None and cost_remaining <= 0:
        from khensu_services.common.security_log import KIND_LLM_BUDGET_EXHAUSTED, record_event
        record_event(KIND_LLM_BUDGET_EXHAUSTED, f"provider={name} (cost budget)")
        raise ProviderUnavailable(
            f"{name}: daily cost budget exhausted — try again after the 24h window resets "
            "or raise KHENSU_LLM_DAILY_COST_BUDGET_USD."
        )
    record_token_usage(name, max_tokens)
    if model:
        record_cost_usd(name, estimate_cost_usd(model, max_tokens))


def provider_backoff_active(name: str) -> bool:
    """True if `name` recently failed enough times that it's still in its
    cooldown window and should be treated as unavailable without retrying."""
    with _backoff_lock:
        entry = _backoff_state.get(name)
    return entry is not None and time.monotonic() < entry[1]


def clear_provider_backoff_for_testing() -> None:
    with _backoff_lock:
        _backoff_state.clear()


@contextmanager
def _provider_call(name: str):
    """Wraps an actual network call: records a failure (and re-raises) on
    any exception, clears backoff state on success."""
    try:
        yield
    except Exception:
        _record_provider_failure(name)
        raise
    else:
        _record_provider_success(name)


def _stream_text(value) -> str:
    """Normalises one streamed delta to text (audit CPL-15): providers send
    ``None`` content on role-only/final deltas, which the accumulators would
    otherwise ``+=`` into a TypeError mid-stream."""
    if value is None:
        return ""
    return value if isinstance(value, str) else str(value)


class ProviderUnavailable(Exception):
    """Raised when a provider is selected but can't actually be used
    (missing package, missing API key). Callers should catch this the same
    way they already catch generic API failures and fall through to the
    next tier (another provider, local LLM, heuristic template)."""


class StructuredCallError(Exception):
    """A provider was reached but didn't return a schema-valid structured
    result after its retry budget. See llm_config.call_claude_structured's
    docstring for why this is distinct from a network/API error."""


@dataclass
class ProviderResult:
    text: str
    model_name: str
    provider_name: str


class LlmProvider(ABC):
    name: str = "unknown"
    # Prompt-side (system + messages) token budget of the provider's model,
    # used to window long chat histories (AUDIT-043). Conservative: leaves
    # room for the reply and the estimate's error.
    _default_input_tokens: int = 8000

    def max_input_tokens(self) -> int:
        """Input-token budget; ``KHENSU_LLM_MAX_INPUT_TOKENS`` overrides."""
        raw = os.environ.get("KHENSU_LLM_MAX_INPUT_TOKENS", "").strip()
        try:
            if raw and int(raw) > 0:
                return int(raw)
        except ValueError:
            pass
        return self._default_input_tokens

    @abstractmethod
    def is_available(self) -> bool:
        """True if this provider has what it needs (package + credentials)
        to actually be called, without making a network request."""

    @abstractmethod
    def model_name(self) -> str:
        ...

    @abstractmethod
    def generate_structured(self, *, system: str, messages: list[dict],
                            max_tokens: int, tool_name: str,
                            tool_description: str, input_schema: dict) -> dict:
        """Returns a dict matching input_schema. Raises ProviderUnavailable
        or StructuredCallError (never returns free text / raw JSON string)."""

    @abstractmethod
    def generate_text(self, *, system: str, user_prompt: str, max_tokens: int) -> str:
        """Returns a free-text completion (used by /copilot/explain, which
        doesn't need a structured schema)."""

    def generate_structured_stream(self, *, system: str, messages: list[dict],
                                   max_tokens: int, tool_name: str,
                                   tool_description: str, input_schema: dict):
        """Yields raw JSON/text string chunks from the LLM. Raises ProviderUnavailable."""
        raise NotImplementedError("Streaming is not supported by this provider")


# ---------------------------------------------------------------------------
