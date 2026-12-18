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
"""Unit tests for `pw_review.diff`."""

from __future__ import annotations

from dataclasses import asdict
import textwrap
import unittest

from pw_review import diff

_SAMPLE_DIFF = textwrap.dedent(
    """\
    diff --git a/pw_kvs/flash_memory.cc b/pw_kvs/flash_memory.cc
    index 1111111..2222222 100644
    --- a/pw_kvs/flash_memory.cc
    +++ b/pw_kvs/flash_memory.cc
    @@ -10,3 +10,4 @@ namespace pw::kvs {
     int Existing() {
    -  return 0;
    +  std::vector<int> items;
    +  return static_cast<int>(items.size());
     }
    @@ -40,2 +41,3 @@ namespace pw::kvs {
     void Other() {
    +  int x = 1;
     }
    diff --git a/pw_kvs/flash_memory.h b/pw_kvs/flash_memory.h
    index 3333333..4444444 100644
    --- a/pw_kvs/flash_memory.h
    +++ b/pw_kvs/flash_memory.h
    @@ -5,1 +5,2 @@
     #pragma once
    +class FlashMemory { ~FlashMemory(); };
    diff --git a/pw_kvs/old.cc b/pw_kvs/old.cc
    deleted file mode 100644
    index 5555555..0000000
    --- a/pw_kvs/old.cc
    +++ /dev/null
    @@ -1,1 +0,0 @@
    -int old = 0;
    """
)


class DiffTest(unittest.TestCase):
    """Tests for `FileDiff` and `parse_unified_diff`."""

    def test_parse_unified_diff_lines_and_serialization(self) -> None:
        """Verifies multi-file diff parsing including deleted files."""
        files = diff.parse_unified_diff(_SAMPLE_DIFF)
        self.assertEqual(
            [f.path for f in files],
            [
                "pw_kvs/flash_memory.cc",
                "pw_kvs/flash_memory.h",
                "pw_kvs/old.cc",
            ],
        )

        cc_diff = files[0]
        self.assertEqual(cc_diff.status, diff.FileStatus.MODIFIED)
        self.assertEqual(cc_diff.touched_paths, ("pw_kvs/flash_memory.cc",))
        self.assertEqual(
            cc_diff.added_lines,
            (
                "  std::vector<int> items;",
                "  return static_cast<int>(items.size());",
                "  int x = 1;",
            ),
        )
        self.assertEqual(cc_diff.removed_lines, ("  return 0;",))
        self.assertEqual(cc_diff.changed_line_count, 4)
        self.assertIn("std::vector<int> items;", cc_diff.changed_text)
        self.assertIn("return 0;", cc_diff.changed_text)
        self.assertIn("  10  int Existing() {", cc_diff.numbered_diff)
        self.assertIn("     -  return 0;", cc_diff.numbered_diff)
        self.assertIn("  11 +  std::vector<int> items;", cc_diff.numbered_diff)
        self.assertIn("  42 +  int x = 1;", cc_diff.numbered_diff)
        self.assertEqual(diff.FileDiff.from_dict(asdict(cc_diff)), cc_diff)

        deleted_diff = files[2]
        self.assertEqual(deleted_diff.status, diff.FileStatus.DELETED)
        self.assertEqual(deleted_diff.removed_lines, ("int old = 0;",))
        self.assertEqual(deleted_diff.added_lines, ())
        self.assertEqual(deleted_diff.hunk_line_ranges, ())
        self.assertFalse(deleted_diff.contains_line(1))
        self.assertEqual(
            diff.FileDiff.from_dict(asdict(deleted_diff)), deleted_diff
        )

        minimal = diff.FileDiff("pw_kvs/empty.cc", (), (), "")
        self.assertEqual(minimal.changed_line_count, 0)
        self.assertEqual(minimal.hunk_line_ranges, ())
        self.assertFalse(minimal.contains_line(1))

    def test_parse_unified_diff_renames_and_empty_files(self) -> None:
        """Verifies renames, empty/binary/mode edits, and unsafe paths."""
        patch = textwrap.dedent(
            """\
            diff --git a/pw_a/pure.cc b/pw_b/pure.cc
            similarity index 100%
            rename from pw_a/pure.cc
            rename to pw_b/pure.cc
            diff --git a/pw_a/edited.cc b/pw_b/edited.cc
            similarity index 80%
            rename from pw_a/edited.cc
            rename to pw_b/edited.cc
            --- a/pw_a/edited.cc
            +++ b/pw_b/edited.cc
            @@ -1,1 +1,2 @@
             int keep = 1;
            +int extra = 2;
            diff --git a/pw_a/empty_added.txt b/pw_a/empty_added.txt
            new file mode 100644
            index 0000000..e69de29
            diff --git a/pw_a/empty_deleted.txt b/pw_a/empty_deleted.txt
            deleted file mode 100644
            index e69de29..0000000
            diff --git a/pw_a/blob.bin b/pw_a/blob.bin
            index 1111111..2222222 100644
            Binary files a/pw_a/blob.bin and b/pw_a/blob.bin differ
            diff --git a/pw_a/script.sh b/pw_a/script.sh
            old mode 100644
            new mode 100755
            """
        )
        files = diff.parse_unified_diff(patch)
        self.assertEqual(
            [(f.path, f.status, f.old_path) for f in files],
            [
                ("pw_b/pure.cc", diff.FileStatus.RENAMED, "pw_a/pure.cc"),
                ("pw_b/edited.cc", diff.FileStatus.RENAMED, "pw_a/edited.cc"),
                ("pw_a/empty_added.txt", diff.FileStatus.ADDED, None),
                ("pw_a/empty_deleted.txt", diff.FileStatus.DELETED, None),
                ("pw_a/blob.bin", diff.FileStatus.MODIFIED, None),
                ("pw_a/script.sh", diff.FileStatus.MODIFIED, None),
            ],
        )
        pure_rename, edited_rename = files[0], files[1]
        self.assertEqual(
            pure_rename.touched_paths, ("pw_a/pure.cc", "pw_b/pure.cc")
        )
        self.assertEqual(pure_rename.hunk_line_ranges, ())
        self.assertFalse(pure_rename.contains_line(1))
        self.assertEqual(
            diff.FileDiff.from_dict(asdict(pure_rename)), pure_rename
        )
        self.assertEqual(edited_rename.hunk_line_ranges, ((1, 2),))
        self.assertTrue(edited_rename.contains_line(2))
        for non_text in files[4:]:
            with self.subTest(path=non_text.path):
                self.assertEqual(non_text.hunk_line_ranges, ())
                self.assertFalse(non_text.contains_line(1))

        self.assertEqual(diff.parse_unified_diff(""), [])
        self.assertEqual(diff.parse_unified_diff("  \n"), [])

        added = diff.parse_unified_diff(
            "diff --git a/pw_a/new.cc b/pw_a/new.cc\n"
            "--- /dev/null\n"
            "+++ b/pw_a/new.cc\n"
            "@@ -0,0 +1,2 @@\n"
            "+int a = 1;\n"
            "+int b = 2;\n"
        )[0]
        self.assertEqual(added.status, diff.FileStatus.ADDED)
        self.assertEqual(added.added_lines, ("int a = 1;", "int b = 2;"))
        self.assertEqual(added.hunk_line_ranges, ((1, 2),))
        self.assertIn("   1 +int a = 1;", added.numbered_diff)

    def test_hunk_line_ranges_and_contains_line(self) -> None:
        """Verifies new-file hunk line ranges skip deletions and markers."""
        files = diff.parse_unified_diff(_SAMPLE_DIFF)
        cc_diff = files[0]
        self.assertEqual(cc_diff.hunk_line_ranges, ((10, 13), (41, 43)))
        for line in (10, 11, 12, 13, 41, 42, 43):
            with self.subTest(included_line=line):
                self.assertTrue(cc_diff.contains_line(line))
        for line in (9, 14, 40, 44):
            with self.subTest(excluded_line=line):
                self.assertFalse(cc_diff.contains_line(line))
        self.assertEqual(diff.FileDiff.from_dict(asdict(cc_diff)), cc_diff)

        edge_diff = diff.parse_unified_diff(
            textwrap.dedent(
                """\
                diff --git a/pw_kvs/edge.cc b/pw_kvs/edge.cc
                --- a/pw_kvs/edge.cc
                +++ b/pw_kvs/edge.cc
                @@ -3,2 +2,0 @@
                -int removed_a = 1;
                -int removed_b = 2;
                @@ -10,1 +8,2 @@
                 int kept = 0;
                +int added = 1;
                \\ No newline at end of file
                """
            )
        )[0]
        self.assertEqual(edge_diff.hunk_line_ranges, ((8, 9),))
        self.assertTrue(edge_diff.contains_line(8))
        self.assertTrue(edge_diff.contains_line(9))
        self.assertFalse(edge_diff.contains_line(2))

        trailing_blank = diff.parse_unified_diff(
            "diff --git a/pw_kvs/b.cc b/pw_kvs/b.cc\n"
            "--- a/pw_kvs/b.cc\n+++ b/pw_kvs/b.cc\n"
            "@@ -1,2 +1,3 @@\n int a = 1;\n+int b = 2;\n \n"
        )[0]
        self.assertEqual(trailing_blank.hunk_line_ranges, ((1, 3),))

    def test_parse_unified_diff_rejects_unsafe_paths(self) -> None:
        """Verifies diffs with unsafe paths fail closed with ValueError."""
        unsafe_cases = [
            (
                "traversal",
                "diff --git a/../escape.cc b/../escape.cc\n"
                "--- a/../escape.cc\n+++ b/../escape.cc\n"
                "@@ -1,1 +1,1 @@\n-int a = 1;\n+int a = 2;\n",
            ),
            (
                "absolute_target",
                "diff --git a/abs.cc b/abs.cc\n"
                "--- a/abs.cc\n+++ /etc/passwd\n"
                "@@ -1,1 +1,1 @@\n-root\n+admin\n",
            ),
            (
                "rename_traversal",
                "diff --git a/../escape.cc b/pw_b/safe.cc\n"
                "similarity index 100%\n"
                "rename from ../escape.cc\nrename to pw_b/safe.cc\n",
            ),
            (
                "rename_absolute",
                "diff --git a/pw_a/safe.cc b/etc/passwd\n"
                "similarity index 100%\n"
                "rename from pw_a/safe.cc\nrename to /etc/passwd\n",
            ),
            (
                "backslash",
                'diff --git "a/pw_a/back\\\\slash.cc" '
                '"b/pw_a/back\\\\slash.cc"\n'
                "index 1111111..2222222 100644\n",
            ),
            (
                "windows_drive",
                "diff --git a/C:/Windows/win.ini b/C:/Windows/win.ini\n"
                "index 1111111..2222222 100644\n",
            ),
            (
                "non_canonical_dot",
                "diff --git a/./RISK.yaml b/./RISK.yaml\n"
                "index 1111111..2222222 100644\n",
            ),
        ]
        for label, bad_patch in unsafe_cases:
            with self.subTest(case=label):
                with self.assertRaises(ValueError):
                    diff.parse_unified_diff(bad_patch)

        for bad in (
            "",
            "pw_a\\b.cc",
            "pw_a/null\x00.cc",
            "pw_a/ctrl\x07.cc",
            "pw_a/del\x7f.cc",
            "pw_a/newline\n.cc",
            "pw_a/bidi\u202e.cc",
            "C:/Windows/win.ini",
            "C:foo.cc",
            "./RISK.yaml",
            "pw_kvs/./RISK.yaml",
            "pw_kvs//flash.cc",
            "pw_kvs/flash.cc/",
            ".",
        ):
            with self.subTest(bad_path=bad):
                self.assertFalse(diff.is_safe_repo_path(bad))

    def test_parse_diff_git_header_mixed_quoting_and_spaces(self) -> None:
        """Verifies diff --git fallback with mixed quoted/unquoted paths."""
        patch = (
            'diff --git a/pw_kvs/bin.dat "b/dir with space/bin.dat"\n'
            "index 1111111..2222222 100644\n"
            'diff --git "a/dir a/f.cc" b/dir/f.cc\n'
            "index 1111111..2222222 100644\n"
            'diff --git "a/x \\" b/y" "b/x \\" b/y"\n'
            "index 1111111..2222222 100644\n"
            "diff --git a/pw_a/foo b/bar.cc b/pw_a/foo b/bar.cc\n"
            "index 1111111..2222222 100644\n"
        )
        files = diff.parse_unified_diff(patch)
        self.assertEqual(
            [f.path for f in files],
            [
                "dir with space/bin.dat",
                "dir/f.cc",
                'x " b/y',
                "pw_a/foo b/bar.cc",
            ],
        )

    def test_parse_octal_utf8_and_custom_git_prefixes(self) -> None:
        """Verifies UTF-8 octal escapes, mnemonicPrefix, and noprefix."""
        oct_path = r"pw_a/mod\303\250le.cc"
        patch = (
            f'diff --git "a/{oct_path}" "b/{oct_path}"\n'
            f'--- "a/{oct_path}"\n'
            f'+++ "b/{oct_path}"\n'
            "@@ -1,1 +1,2 @@\n int a = 1;\n+int b = 2;\n"
            "diff --git i/RISK.yaml w/RISK.yaml\n"
            "--- i/RISK.yaml\n+++ w/RISK.yaml\n"
            "@@ -1 +1,2 @@\n schema_version: 1\n+# edit\n"
            "diff --git i/pw_a/blob.bin w/pw_a/blob.bin\n"
            "index 1111111..2222222 100644\n"
            "diff --git b/top.cc b/top.cc\n"
            "--- b/top.cc\n+++ b/top.cc\n"
            "@@ -1 +1,2 @@\n int x;\n+int y;\n"
        )
        files = diff.parse_unified_diff(patch)
        self.assertEqual(
            [f.path for f in files],
            ["pw_a/modèle.cc", "RISK.yaml", "pw_a/blob.bin", "b/top.cc"],
        )

    def test_parse_format_patch_blank_context_formfeed_copy_and_plain_diff(
        self,
    ) -> None:
        """Verifies format-patch, blank context, form-feed, copy, diff -u."""
        fmt_patch = (
            "From 1234567890 Mon Sep 17 00:00:00 2001\n"
            "Subject: [PATCH] Demo\n\n"
            "Mentions:\n--- a/fake.cc\n+++ b/fake.cc\n---\n"
            "diff --git a/pw_a/foo.cc b/pw_a/foo.cc\n"
            "--- a/pw_a/foo.cc\n+++ b/pw_a/foo.cc\n"
            "@@ -1,3 +1,4 @@\n"
            " int a = 1;\n"
            "\n"  # space-stripped blank context line
            "+const char* f = \"\x0c@@ -1,1 +99,1 @@\";\n"
            " int z = 2;\n"
            "-- \n2.45.0\n"
        )
        files = diff.parse_unified_diff(fmt_patch)
        self.assertEqual([f.path for f in files], ["pw_a/foo.cc"])
        self.assertEqual(files[0].removed_lines, ())
        self.assertEqual(
            files[0].added_lines, ('const char* f = "\x0c@@ -1,1 +99,1 @@";',)
        )
        self.assertEqual(files[0].hunk_line_ranges, ((1, 4),))

        copy_patch = (
            "diff --git a/pw_a/src.cc b/pw_b/dst.cc\n"
            "similarity index 100%\n"
            "copy from pw_a/src.cc\n"
            "copy to pw_b/dst.cc\n"
        )
        copied = diff.parse_unified_diff(copy_patch)[0]
        self.assertEqual(copied.status, diff.FileStatus.COPIED)
        self.assertEqual(copied.old_path, "pw_a/src.cc")
        self.assertEqual(copied.touched_paths, ("pw_b/dst.cc",))

        plain_diff = (
            "--- pw_a/one.cc\t2026-01-01 00:00:00\n"
            "+++ pw_a/one.cc\t2026-01-01 00:00:01\n"
            "@@ -1,1 +1,2 @@\n int a;\n+int b;\n"
            "--- pw_a/two.cc\t2026-01-01 00:00:00\n"
            "+++ pw_a/two.cc\t2026-01-01 00:00:01\n"
            "@@ -1,1 +1,2 @@\n int c;\n+int d;\n"
        )
        plain_files = diff.parse_unified_diff(plain_diff)
        self.assertEqual(
            [f.path for f in plain_files], ["pw_a/one.cc", "pw_a/two.cc"]
        )

    def test_parse_unified_diff_rejects_merge_diffs_and_garbage(self) -> None:
        """Verifies combined diffs, garbage input, and bad from_dict fail."""
        with self.assertRaisesRegex(ValueError, "Combined/merge"):
            diff.parse_unified_diff(
                "diff --cc pw_a/m.cc\n@@@ -1,1 -1,1 +1,2 @@@\n++int x;\n"
            )
        with self.assertRaisesRegex(ValueError, "no unified diff headers"):
            diff.parse_unified_diff("not a patch at all\n")
        with self.assertRaisesRegex(ValueError, "added_lines"):
            diff.FileDiff.from_dict(
                {"path": "pw_a/x.cc", "added_lines": "not-a-list"}
            )
        # Git typechange (deleted regular file + added symlink) merges cleanly.
        typechange = (
            "diff --git a/pw_a/link b/pw_a/link\n"
            "deleted file mode 100644\n"
            "--- a/pw_a/link\n+++ /dev/null\n@@ -1 +0,0 @@\n-old\n"
            "diff --git a/pw_a/link b/pw_a/link\n"
            "new file mode 120000\n"
            "--- /dev/null\n+++ b/pw_a/link\n@@ -0,0 +1 @@\n+target\n"
        )
        tc_files = diff.parse_unified_diff(typechange)
        self.assertEqual(len(tc_files), 1)
        self.assertEqual(tc_files[0].status, diff.FileStatus.MODIFIED)
        self.assertEqual(tc_files[0].added_lines, ("target",))
        self.assertEqual(tc_files[0].removed_lines, ("old",))


if __name__ == "__main__":
    unittest.main()
