# Copyright 2026 The Pigweed Authors
#
# Licensed under the Apache License, Version 2.0 (the "License"); you may not
# use this file except in compliance with the License. You may obtain a copy of
# the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
# WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
# License for the specific language governing permissions and limitations under
# the License.
"""On-disk review run directory layout and manifest state machine."""

from __future__ import annotations

from collections.abc import Mapping
from dataclasses import asdict, dataclass, fields
from enum import Enum
import json
import os
from pathlib import Path
import tempfile
from typing import Any

from pw_review import plan
from pw_review.errors import ReviewerError

MANIFEST_SCHEMA_VERSION = 1


class RunPhase(str, Enum):
    """Lifecycle state recorded in `manifest.json`."""

    PLANNED = "planned"


@dataclass(frozen=True)
class RunManifest:
    """Authoritative state and plan snapshot stored in `manifest.json`."""

    phase: RunPhase
    plan: plan.ReviewPlan
    schema_version: int = MANIFEST_SCHEMA_VERSION

    def to_dict(self) -> dict[str, Any]:
        """Serializes this manifest into a JSON-compatible mapping."""
        return {
            "schema_version": self.schema_version,
            "phase": self.phase.value,
            "plan": asdict(self.plan),
        }

    @classmethod
    def from_dict(cls, data: Mapping[str, Any]) -> RunManifest:
        """Constructs a `RunManifest` from decoded JSON data."""
        version = data.get("schema_version")
        if isinstance(version, bool) or version != MANIFEST_SCHEMA_VERSION:
            raise ReviewerError(
                f"Unsupported manifest schema_version: {version!r}",
                code="invalid_manifest",
                hint="start a new review run via 'plan'",
            )
        try:
            plan.reject_unknown_keys(
                data, frozenset(f.name for f in fields(cls)), "manifest"
            )
            phase = RunPhase(data["phase"])
            review_plan = plan.ReviewPlan.from_dict(data["plan"])
        except (KeyError, TypeError, ValueError) as exc:
            raise ReviewerError(
                f"Invalid manifest data: {exc}",
                code="invalid_manifest",
                hint="start a new review run via 'plan'",
            ) from exc
        return cls(phase=phase, plan=review_plan, schema_version=version)


def _json_default(obj: Any) -> str:
    if isinstance(obj, Path):
        return str(obj)
    raise TypeError(
        f"Object of type {type(obj).__name__} is not JSON serializable"
    )


def write_atomic(path: Path, text: str) -> None:
    """Atomically writes UTF-8 `text` to `path` via sibling temp + replace."""
    path.parent.mkdir(parents=True, exist_ok=True)
    tmp_path: Path | None = None
    try:
        # `delete=False` keeps the file after closing so `os.replace` can move
        # it atomically (required on Windows and to survive `with` exit).
        with tempfile.NamedTemporaryFile(
            mode="w",
            encoding="utf-8",
            dir=path.parent,
            prefix=f".{path.name}.",
            suffix=".tmp",
            delete=False,
        ) as handle:
            tmp_path = Path(handle.name)
            handle.write(text)
        os.replace(tmp_path, path)
    except BaseException:
        # Because `delete=False` disables automatic cleanup on `with` exit,
        # remove any partial temp file on errors or KeyboardInterrupt before
        # re-raising.
        if tmp_path is not None:
            tmp_path.unlink(missing_ok=True)
        raise


class RunDir:
    """Single owner of run-directory paths and `manifest.json` transitions."""

    def __init__(self, root: Path) -> None:
        self.root = root

    @property
    def manifest_path(self) -> Path:
        """Path to `manifest.json`."""
        return self.root / "manifest.json"

    @property
    def target_patch_path(self) -> Path:
        """Path to `target.patch`."""
        return self.root / "target.patch"

    def prompt_path(self, prompt_id: str) -> Path:
        """Path to `<prompt_id>.prompt.md`."""
        return self.root / f"{prompt_id}.prompt.md"

    def prompt_patch_path(self, prompt_id: str) -> Path:
        """Path to `<prompt_id>.patch`."""
        return self.root / f"{prompt_id}.patch"

    def load_manifest(self) -> RunManifest:
        """Loads and validates `manifest.json` from this run directory."""
        try:
            raw_text = self.manifest_path.read_text(encoding="utf-8")
        except FileNotFoundError as exc:
            raise ReviewerError(
                f"Missing review manifest: {self.manifest_path}",
                code="manifest_not_found",
                hint="run 'plan' first or check the --out-dir path",
            ) from exc
        try:
            raw = json.loads(raw_text)
        except json.JSONDecodeError as exc:
            raise ReviewerError(
                f"Corrupt manifest JSON in {self.manifest_path}: {exc}",
                code="invalid_manifest",
                hint="start a new review run via 'plan'",
            ) from exc
        if not isinstance(raw, Mapping):
            raise ReviewerError(
                f"Manifest root must be a JSON object: {self.manifest_path}",
                code="invalid_manifest",
                hint="start a new review run via 'plan'",
            )
        return RunManifest.from_dict(raw)

    def save_manifest(self, manifest: RunManifest) -> None:
        """Atomically commits `manifest` to `manifest.json`."""
        write_atomic(
            self.manifest_path,
            json.dumps(
                manifest.to_dict(),
                indent=2,
                default=_json_default,
                allow_nan=False,
            )
            + "\n",
        )

    @classmethod
    def create(
        cls,
        root: Path,
        review_plan: plan.ReviewPlan,
        *,
        diff_text: str | None = None,
    ) -> tuple[RunDir, RunManifest]:
        """Initializes a fresh run directory and commits `PLANNED` state.

        Refuses to overwrite an existing `manifest.json`. Writes `target.patch`
        (when `diff_text` is provided) and all prompt artifacts before
        atomically committing `manifest.json`.
        """
        run_dir = cls(root)
        if run_dir.manifest_path.exists():
            raise ReviewerError(
                f"Review manifest already exists: {run_dir.manifest_path}",
                code="manifest_already_exists",
                hint=(
                    "pass a fresh --out-dir or omit --out-dir to auto-create "
                    "one"
                ),
            )
        root.mkdir(parents=True, exist_ok=True)
        if diff_text is not None:
            write_atomic(run_dir.target_patch_path, diff_text)

        for prompt in review_plan.prompts:
            suite_patch_path = run_dir.prompt_patch_path(prompt.prompt_id)
            rendered = plan.render_prompt_markdown(
                prompt,
                rules_by_id=review_plan.rules_by_id,
                files_by_path=review_plan.files_by_path,
                commit_message=review_plan.commit_message,
                repo_root=review_plan.repo_root,
                patch_path=suite_patch_path,
            )
            if rendered.uses_patch_file:
                write_atomic(suite_patch_path, rendered.patch_text + "\n")
            write_atomic(
                run_dir.prompt_path(prompt.prompt_id), rendered.markdown
            )

        manifest = RunManifest(phase=RunPhase.PLANNED, plan=review_plan)
        run_dir.save_manifest(manifest)
        return run_dir, manifest
