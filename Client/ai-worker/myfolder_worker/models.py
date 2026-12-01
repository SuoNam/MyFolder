from __future__ import annotations

from typing import Any, Literal
from urllib.parse import urlsplit
from pydantic import BaseModel, ConfigDict, Field, SecretStr, field_validator


class StrictModel(BaseModel):
    model_config = ConfigDict(extra="forbid", strict=True)


class ModelConfig(StrictModel):
    baseUrl: str = Field(min_length=1, max_length=2048)
    model: str = Field(min_length=1, max_length=128)
    apiKey: SecretStr = SecretStr("")

    @field_validator("apiKey")
    @classmethod
    def bounded_secret(cls, value: SecretStr) -> SecretStr:
        if len(value.get_secret_value()) > 4096 or any(ch in value.get_secret_value() for ch in "\r\n"):
            raise ValueError("invalid credential")
        return value

    @field_validator("baseUrl")
    @classmethod
    def valid_url(cls, value: str) -> str:
        if any(ord(ch) < 32 for ch in value):
            raise ValueError("invalid endpoint")
        parsed = urlsplit(value)
        if parsed.scheme not in ("http", "https") or not parsed.hostname or parsed.username or parsed.password or parsed.query or parsed.fragment:
            raise ValueError("invalid endpoint")
        return value.rstrip("/")


class Budget(StrictModel):
    maxSteps: int = Field(default=8, ge=1, le=32)
    complexMaxSteps: int | None = Field(default=None, ge=1, le=32)
    maxDurationMs: int | None = Field(default=None, ge=1000, le=300000)  # Only connection diagnostics use an absolute deadline.
    maxTokens: int | None = Field(default=None, ge=512, le=100000)  # Legacy IPC field; not enforced.
    maxOutputTokens: int | None = Field(default=None, ge=128, le=4096)  # Legacy IPC field; not enforced.


class Job(StrictModel):
    kind: Literal["IDENTIFY", "EXPLORE", "CHECK_AVAILABILITY", "TEST_MODEL"]
    software: dict[str, Any] = Field(default_factory=dict)
    previousExploration: dict[str, Any] = Field(default_factory=dict)
    model: ModelConfig
    budget: Budget = Field(default_factory=Budget)
    shareToolOutput: bool = False
    plainDescription: bool = False
    automatic: bool = False
    researchSoftware: bool = False
    deepResearch: bool = False
    researchScopes: list[str] = Field(default_factory=list, max_length=24)

    @property
    def total_timeout_seconds(self) -> float | None:
        if self.kind != "TEST_MODEL" or self.budget.maxDurationMs is None:
            return None
        return self.budget.maxDurationMs / 1000


class ToolDecision(StrictModel):
    action: Literal["tool"]
    tool: Literal["list_files", "read_text", "run_entry", "run_program", "check_files", "read_metadata", "find_files"]
    arguments: dict[str, Any]
    reason: str = Field(min_length=1, max_length=1024)


class IdentityInference(StrictModel):
    name: str = Field(max_length=256)
    category: Literal["SOFTWARE", "PROJECT", "UNKNOWN"]
    purpose: str = Field(max_length=2048)
    confidence: Literal["EVIDENCED", "INFERRED", "UNKNOWN"]


class CapabilityDescription(StrictModel):
    name: str = Field(min_length=1, max_length=256)
    description: str = Field(max_length=4096)
    contains: list[str] = Field(default_factory=list, max_length=64)
    inferredPurpose: str = Field(default="", max_length=2048)
    evidenceIds: list[str] = Field(default_factory=list, max_length=16)
    confidence: Literal["EVIDENCED", "INFERRED"] = "INFERRED"
    availability: Literal["UNKNOWN"] = "UNKNOWN"
    probeEvidenceId: str = Field(default="", max_length=16)

    @field_validator("contains", "evidenceIds")
    @classmethod
    def bounded_items(cls, value: list[str]) -> list[str]:
        if any(len(item) > 512 for item in value):
            raise ValueError("item too long")
        return value


class ResearchComponent(StrictModel):
    name: str = Field(min_length=1, max_length=120)
    kind: Literal["ENVIRONMENT", "EXTENSION", "MODEL", "COMPONENT", "ENTRY_POINT"]
    description: str = Field(default="", max_length=240)
    evidenceIds: list[str] = Field(min_length=1, max_length=4)


class FinishDecision(StrictModel):
    action: Literal["finish"]
    description: str = Field(max_length=8192)
    identifiedAs: IdentityInference
    capabilities: list[CapabilityDescription] = Field(default_factory=list, max_length=32)
    researchComponents: list[ResearchComponent] | None = Field(default=None, max_length=16)


class WorkerError(Exception):
    def __init__(self, code: str, message: str):
        super().__init__(message)
        self.code = code
        self.message = message
