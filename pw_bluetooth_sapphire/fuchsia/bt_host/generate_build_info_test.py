#!/usr/bin/env python3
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
"""Tests for generate_build_info."""

from pathlib import Path
import tempfile
import unittest

import generate_build_info


class GenerateBuildInfoTest(unittest.TestCase):
    """Unit tests for bt-host build_info.txt generation."""

    def test_full_provenance_with_local_commits(self) -> None:
        """Verifies full provenance rendering with local commits and SDK ID."""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            stable = tmp_dir / "stable-status.txt"
            volatile = tmp_dir / "volatile-status.txt"
            manifest = tmp_dir / "manifest.json"
            output = tmp_dir / "build_info.txt"

            stable.write_text(
                "\n".join(
                    [
                        (
                            "STABLE_GIT_COMMIT "
                            "8299ec8bbc04abcdef0123456789abcdef012345"
                        ),
                        "STABLE_GIT_TREE_DIRTY 1",
                        "STABLE_GIT_BRANCH upf-stack",
                        "STABLE_GIT_UPSTREAM origin/main",
                        (
                            "STABLE_GIT_MERGE_BASE "
                            "bc5b7f3b81eb3f0a7430102280ce2622bc4f3214"
                        ),
                        "STABLE_GIT_LOCAL_COMMIT_COUNT 2",
                        (
                            "STABLE_GIT_LOCAL_COMMITS "
                            "8299ec8bbc04 Fix pairing (Change-Id: I111)\t"
                            "0b31f36b0c32 Roll SDK "
                            "(Reviewed-on: https://pwrev.dev/466865)"
                        ),
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            volatile.write_text(
                "BUILD_TIMESTAMP 1700000000\n",
                encoding="utf-8",
            )
            manifest.write_text(
                '{"id": "33.20260911.5.1"}\n',
                encoding="utf-8",
            )

            rc = generate_build_info.main(
                [
                    "--status-file",
                    str(volatile),
                    "--status-file",
                    str(stable),
                    "--sdk-manifest",
                    str(manifest),
                    "--fuchsia-api-level",
                    "31",
                    "--output",
                    str(output),
                ]
            )
            self.assertEqual(rc, 0)
            lines = output.read_text(encoding="utf-8").splitlines()
            self.assertEqual(
                lines,
                [
                    "commit=8299ec8bbc04abcdef0123456789abcdef012345",
                    "dirty=true",
                    "branch=upf-stack",
                    "upstream=origin/main",
                    "merge_base=bc5b7f3b81eb3f0a7430102280ce2622bc4f3214",
                    "fuchsia_sdk_version=33.20260911.5.1",
                    "fuchsia_api_level=31",
                    "build_timestamp=2023-11-14T22:13:20Z",
                    "local_commit_count=2",
                    "local_commit=8299ec8bbc04 Fix pairing (Change-Id: I111)",
                    (
                        "local_commit=0b31f36b0c32 Roll SDK "
                        "(Reviewed-on: https://pwrev.dev/466865)"
                    ),
                ],
            )

    def test_tolerates_missing_git_and_sdk_metadata(self) -> None:
        """Verifies missing status keys fall back cleanly to unknown."""
        rendered = generate_build_info.format_build_info({})
        self.assertEqual(
            rendered.splitlines(),
            [
                "commit=unknown",
                "dirty=false",
                "branch=unknown",
                "upstream=unknown",
                "merge_base=unknown",
                "fuchsia_sdk_version=unknown",
                "fuchsia_api_level=unknown",
                "build_timestamp=unknown",
                "local_commit_count=0",
            ],
        )

    def test_malformed_manifest_raises(self) -> None:
        """Verifies an unreadable or malformed --sdk-manifest fails."""
        self.assertEqual(generate_build_info.read_sdk_version(None), "unknown")

        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            stable = tmp_dir / "stable-status.txt"
            stable.write_text("STABLE_GIT_COMMIT abc123\n", encoding="utf-8")

            bad_json = tmp_dir / "bad.json"
            bad_json.write_text("{not-json", encoding="utf-8")
            non_object = tmp_dir / "list.json"
            non_object.write_text('["33.20260911.5.1"]', encoding="utf-8")
            missing_id = tmp_dir / "missing_id.json"
            missing_id.write_text('{"id": "   "}', encoding="utf-8")

            for manifest, expected_exc in (
                (tmp_dir / "does_not_exist.json", OSError),
                (bad_json, ValueError),
                (non_object, ValueError),
                (missing_id, ValueError),
            ):
                with self.subTest(manifest=manifest.name):
                    output = tmp_dir / f"{manifest.stem}_build_info.txt"
                    with self.assertRaises(expected_exc):
                        generate_build_info.main(
                            [
                                "--status-file",
                                str(stable),
                                "--sdk-manifest",
                                str(manifest),
                                "--output",
                                str(output),
                            ]
                        )
                    self.assertFalse(output.exists())

    def test_unstamped_build_reports_unknown_timestamp(self) -> None:
        """Verifies build_timestamp=unknown when volatile-status is absent."""
        rendered = generate_build_info.format_build_info(
            {"STABLE_GIT_COMMIT": "abc123"}
        )
        self.assertIn("build_timestamp=unknown", rendered.splitlines())
        self.assertEqual(generate_build_info.format_timestamp(""), "unknown")
        self.assertEqual(generate_build_info.format_timestamp("  "), "unknown")

    def test_truncates_local_commits_but_keeps_total_count(self) -> None:
        """Verifies the list is capped at MAX_LOCAL_COMMITS, newest first."""
        limit = generate_build_info.MAX_LOCAL_COMMITS
        commits = "\t".join(
            f"{idx:012x} Commit {idx}" for idx in range(limit + 5)
        )
        rendered = generate_build_info.format_build_info(
            {
                "STABLE_GIT_LOCAL_COMMIT_COUNT": str(limit + 5),
                "STABLE_GIT_LOCAL_COMMITS": commits,
            }
        )
        lines = rendered.splitlines()
        self.assertIn(f"local_commit_count={limit + 5}", lines)
        commit_lines = [
            line for line in lines if line.startswith("local_commit=")
        ]
        self.assertEqual(len(commit_lines), limit)
        self.assertTrue(commit_lines[0].endswith("Commit 0"))
        self.assertTrue(commit_lines[-1].endswith(f"Commit {limit - 1}"))

    def test_sanitizes_newlines_and_non_integer_timestamps(self) -> None:
        """Verifies single-line sanitization and raw timestamp fallback."""
        rendered = generate_build_info.format_build_info(
            {
                "STABLE_GIT_COMMIT": "abc123\r\nextra",
                "STABLE_GIT_BRANCH": "feat\nbranch",
                "STABLE_GIT_LOCAL_COMMIT_COUNT": "not-an-int",
                "STABLE_GIT_LOCAL_COMMITS": (
                    "abc123 line1\r\nline2\t  \tdef456 ok"
                ),
                "BUILD_TIMESTAMP": "2026-11-10T00:00:00Z\r\n",
            },
            fuchsia_sdk_version="33.1\n",
            fuchsia_api_level="31\r",
        )
        self.assertEqual(
            rendered.splitlines(),
            [
                "commit=abc123  extra",
                "dirty=false",
                "branch=feat branch",
                "upstream=unknown",
                "merge_base=unknown",
                "fuchsia_sdk_version=33.1",
                "fuchsia_api_level=31",
                "build_timestamp=2026-11-10T00:00:00Z",
                "local_commit_count=2",
                "local_commit=abc123 line1  line2",
                "local_commit=def456 ok",
            ],
        )

    def test_handles_non_utf8_status_bytes_and_nested_output_dir(self) -> None:
        """Verifies Latin-1 status bytes are replaced and parent dirs exist."""
        with tempfile.TemporaryDirectory() as tmp:
            tmp_dir = Path(tmp)
            stable = tmp_dir / "stable-status.txt"
            stable.write_bytes(
                b"STABLE_GIT_COMMIT abc123\n"
                b"STABLE_GIT_LOCAL_COMMIT_COUNT 1\n"
                b"STABLE_GIT_LOCAL_COMMITS abc123 Fix byte \xe9 bug\n"
            )
            nested_output = tmp_dir / "nested" / "dir" / "build_info.txt"

            rc = generate_build_info.main(
                [
                    "--status-file",
                    str(stable),
                    "--output",
                    str(nested_output),
                ]
            )
            self.assertEqual(rc, 0)
            content = nested_output.read_text(encoding="utf-8")
            self.assertIn("local_commit=abc123 Fix byte \ufffd bug", content)


if __name__ == "__main__":
    unittest.main()
