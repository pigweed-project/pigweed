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
"""Unit tests for embossc_runner."""

from __future__ import annotations

import builtins
import contextlib
import io
import json
import os
from pathlib import Path
import shlex
import tempfile
import textwrap
import unittest

import embossc_runner


def _write_fake_embossc(script_path: Path, body: str) -> None:
    script_path.write_text(textwrap.dedent(body), encoding='utf-8')


def _parse_depfile(content: str) -> tuple[str, list[str]]:
    lines = content.splitlines()
    if len(lines) != 1:
        raise AssertionError(f'Expected single-line depfile, got: {content!r}')
    target, sep, deps = lines[0].partition(':')
    if not sep:
        raise AssertionError(f'Missing colon in depfile: {content!r}')
    return target, shlex.split(deps)


class EmbosscRunnerTest(unittest.TestCase):
    """Tests for embossc_runner CLI argument handling and depfile output."""

    def setUp(self) -> None:
        self._temp_dir = tempfile.TemporaryDirectory()
        self.addCleanup(self._temp_dir.cleanup)
        self.root = Path(self._temp_dir.name)
        self._prev_cwd = Path.cwd()
        self.addCleanup(os.chdir, self._prev_cwd)

    def test_direct_invocation_without_depfile(self) -> None:
        fake_embossc = self.root / 'embossc'
        recorded_argv = self.root / 'argv.json'
        _write_fake_embossc(
            fake_embossc,
            f"""
            import json

            def main(argv):
                with open({str(recorded_argv)!r}, 'w', encoding='utf-8') as f:
                    json.dump(argv, f)
                return 0
            """,
        )

        embossc_args = [
            str(fake_embossc),
            '--generate',
            'cc',
            '--no-cc-enum-traits',
            'foo.emb',
        ]
        exit_code = embossc_runner.run(embossc_args)

        self.assertEqual(exit_code, 0)
        self.assertEqual(
            json.loads(recorded_argv.read_text(encoding='utf-8')),
            embossc_args,
        )

    def test_depfile_records_direct_and_transitive_imports(self) -> None:
        """Records direct and transitive .emb inputs as normalized paths."""
        src_dir = self.root / 'src'
        build_dir = self.root / 'out' / 'build'
        import_dir_empty = src_dir / 'empty_imports'
        import_dir_real = src_dir / 'imports'
        import_dir_empty.mkdir(parents=True)
        import_dir_real.mkdir(parents=True)
        build_dir.mkdir(parents=True)

        (src_dir / 'top.emb').write_text('import "mid.emb"\n', encoding='utf-8')
        (import_dir_real / 'mid.emb').write_text(
            'import "leaf.emb"\n', encoding='utf-8'
        )
        (import_dir_real / 'leaf.emb').write_text('# leaf\n', encoding='utf-8')

        fake_embossc = self.root / 'embossc'
        _write_fake_embossc(
            fake_embossc,
            """
            import os

            def main(argv):
                import_dirs = []
                i = 1
                input_file = None
                while i < len(argv):
                    if argv[i] == '--import-dir':
                        import_dirs.append(argv[i + 1])
                        i += 2
                    else:
                        input_file = argv[i]
                        i += 1

                def read_emb(name):
                    for directory in import_dirs:
                        candidate = os.path.join(directory, name)
                        try:
                            with open(candidate, 'r', encoding='utf-8') as f:
                                return f.read()
                        except FileNotFoundError:
                            continue
                    raise FileNotFoundError(name)

                queue = [input_file]
                while queue:
                    text = read_emb(queue.pop(0))
                    for line in text.splitlines():
                        if line.startswith('import "'):
                            queue.append(line.split('"')[1])
                return 0
            """,
        )

        os.chdir(build_dir)
        depfile = Path('gen/sub/top_header.d')
        depfile_output = 'gen/src/top.emb.h'
        original_open = builtins.open

        exit_code = embossc_runner.run(
            [
                '--depfile',
                str(depfile),
                '--depfile-output',
                depfile_output,
                str(fake_embossc),
                '--import-dir',
                '.',
                '--import-dir',
                '../../src/empty_imports',
                '--import-dir',
                '../../src/imports',
                '../../src/top.emb',
            ]
        )

        self.assertEqual(exit_code, 0)
        self.assertIs(builtins.open, original_open)
        self.assertTrue(depfile.is_file())

        content = depfile.read_text(encoding='utf-8')
        self.assertTrue(content.endswith('\n'))
        self.assertNotIn(r'\\', content)
        self.assertFalse(content.splitlines()[0].endswith(' '))

        target, deps = _parse_depfile(content)
        self.assertEqual(target, depfile_output)
        self.assertEqual(
            deps,
            [
                '../../src/imports/leaf.emb',
                '../../src/imports/mid.emb',
                '../../src/top.emb',
            ],
        )
        for dep in deps:
            self.assertFalse(os.path.isabs(dep))

    def test_depfile_records_pathlike_and_deduplicates(self) -> None:
        """Records PathLike inputs and deduplicates repeated .emb opens."""
        emb_file = self.root / 'a.emb'
        emb_file.write_text('# a\n', encoding='utf-8')
        fake_embossc = self.root / 'embossc'
        _write_fake_embossc(
            fake_embossc,
            """
            from pathlib import Path

            def main(argv):
                with open(argv[1], 'r', encoding='utf-8') as f:
                    f.read()
                with open(Path(argv[1]), encoding='utf-8') as f:
                    f.read()
                return 0
            """,
        )

        os.chdir(self.root)
        depfile = Path('dedup.d')
        exit_code = embossc_runner.run(
            [
                '--depfile',
                str(depfile),
                '--depfile-output',
                'gen/a.emb.h',
                str(fake_embossc),
                str(emb_file),
            ]
        )

        self.assertEqual(exit_code, 0)
        target, deps = _parse_depfile(depfile.read_text(encoding='utf-8'))
        self.assertEqual(target, 'gen/a.emb.h')
        self.assertEqual(deps, ['a.emb'])

    def test_depfile_excludes_non_emb_files(self) -> None:
        """Excludes non-.emb files from the generated depfile."""
        emb_file = self.root / 'a.emb'
        txt_file = self.root / 'notes.txt'
        emb_file.write_text('# a\n', encoding='utf-8')
        txt_file.write_text('ignore me\n', encoding='utf-8')
        fake_embossc = self.root / 'embossc'
        _write_fake_embossc(
            fake_embossc,
            """
            def main(argv):
                with open(argv[1], 'r', encoding='utf-8') as f:
                    f.read()
                with open(argv[2], 'r', encoding='utf-8') as f:
                    f.read()
                return 0
            """,
        )

        os.chdir(self.root)
        depfile = Path('non_emb.d')
        exit_code = embossc_runner.run(
            [
                '--depfile',
                str(depfile),
                '--depfile-output',
                'gen/a.emb.h',
                str(fake_embossc),
                str(emb_file),
                str(txt_file),
            ]
        )

        self.assertEqual(exit_code, 0)
        target, deps = _parse_depfile(depfile.read_text(encoding='utf-8'))
        self.assertEqual(target, 'gen/a.emb.h')
        self.assertEqual(deps, ['a.emb'])

    def test_depfile_excludes_write_mode_emb_files(self) -> None:
        """Excludes .emb files opened in write or read-write modes."""
        read_emb = self.root / 'input.emb'
        rw_emb = self.root / 'read_write.emb'
        append_emb = self.root / 'append.emb'
        read_emb.write_text('# input\n', encoding='utf-8')
        rw_emb.write_text('# rw\n', encoding='utf-8')
        append_emb.write_text('# append\n', encoding='utf-8')
        fake_embossc = self.root / 'embossc'
        _write_fake_embossc(
            fake_embossc,
            """
            def main(argv):
                with open(argv[1], 'r', encoding='utf-8') as f:
                    f.read()
                with open('written.emb', 'w', encoding='utf-8') as f:
                    f.write('# write\\n')
                with open(argv[2], 'r+', encoding='utf-8') as f:
                    f.read()
                with open(argv[3], 'a', encoding='utf-8') as f:
                    f.write('# more\\n')
                return 0
            """,
        )

        os.chdir(self.root)
        depfile = Path('modes.d')
        exit_code = embossc_runner.run(
            [
                '--depfile',
                str(depfile),
                '--depfile-output',
                'gen/input.emb.h',
                str(fake_embossc),
                str(read_emb),
                str(rw_emb),
                str(append_emb),
            ]
        )

        self.assertEqual(exit_code, 0)
        target, deps = _parse_depfile(depfile.read_text(encoding='utf-8'))
        self.assertEqual(target, 'gen/input.emb.h')
        self.assertEqual(deps, ['input.emb'])

    def test_depfile_not_written_on_nonzero_exit(self) -> None:
        """Does not write a depfile when embossc fails."""
        emb_file = self.root / 'bad.emb'
        emb_file.write_text('syntax error\n', encoding='utf-8')
        fake_embossc = self.root / 'embossc'
        _write_fake_embossc(
            fake_embossc,
            """
            def main(argv):
                with open(argv[1], 'r', encoding='utf-8') as f:
                    f.read()
                return 1
            """,
        )

        os.chdir(self.root)
        depfile = Path('bad.d')
        original_open = builtins.open
        exit_code = embossc_runner.run(
            [
                '--depfile',
                str(depfile),
                '--depfile-output',
                'gen/bad.emb.h',
                str(fake_embossc),
                str(emb_file),
            ]
        )

        self.assertEqual(exit_code, 1)
        self.assertIs(builtins.open, original_open)
        self.assertFalse(depfile.exists())

    def test_builtins_open_restored_on_exception(self) -> None:
        fake_embossc = self.root / 'embossc'
        _write_fake_embossc(
            fake_embossc,
            """
            def main(_argv):
                raise RuntimeError('boom')
            """,
        )

        os.chdir(self.root)
        depfile = Path('boom.d')
        original_open = builtins.open
        with self.assertRaisesRegex(RuntimeError, 'boom'):
            embossc_runner.run(
                [
                    '--depfile',
                    str(depfile),
                    '--depfile-output',
                    'gen/boom.emb.h',
                    str(fake_embossc),
                ]
            )

        self.assertIs(builtins.open, original_open)
        self.assertFalse(depfile.exists())

    def test_depfile_fails_when_no_emb_inputs_opened(self) -> None:
        """Fails loudly without writing a depfile when no .emb files open."""
        for return_expr in ('0', 'None'):
            with self.subTest(return_expr=return_expr):
                fake_embossc = self.root / f'embossc_{return_expr}'
                _write_fake_embossc(
                    fake_embossc,
                    f"""
                    def main(_argv):
                        return {return_expr}
                    """,
                )

                os.chdir(self.root)
                depfile = Path(f'empty_{return_expr}.d')
                stderr = io.StringIO()
                with contextlib.redirect_stderr(stderr):
                    exit_code = embossc_runner.run(
                        [
                            '--depfile',
                            str(depfile),
                            '--depfile-output',
                            'gen/empty.emb.h',
                            str(fake_embossc),
                        ]
                    )

                self.assertNotEqual(exit_code, 0)
                self.assertTrue(stderr.getvalue().strip())
                self.assertFalse(depfile.exists())

    def test_depfile_escapes_special_characters(self) -> None:
        """Escapes spaces, '#', and '$' in output and dependency paths."""
        special_dir = self.root / 'dir with space'
        special_dir.mkdir()
        special_emb = special_dir / 'a#b$c.emb'
        special_emb.write_text('# special\n', encoding='utf-8')
        fake_embossc = self.root / 'embossc'
        _write_fake_embossc(
            fake_embossc,
            """
            def main(argv):
                with open(argv[1], 'r', encoding='utf-8') as f:
                    f.read()
                return 0
            """,
        )

        os.chdir(self.root)
        depfile = Path('special.d')
        exit_code = embossc_runner.run(
            [
                '--depfile',
                str(depfile),
                '--depfile-output',
                'gen/out file#1$x.emb.h',
                str(fake_embossc),
                str(special_emb),
            ]
        )

        self.assertEqual(exit_code, 0)
        content = depfile.read_text(encoding='utf-8')
        self.assertEqual(
            content,
            r'gen/out\ file\#1$$x.emb.h: dir\ with\ space/a\#b$$c.emb' + '\n',
        )

    def test_mismatched_and_missing_flags_return_nonzero(self) -> None:
        invalid_invocations = [
            [],
            ['--depfile', 'a.d', 'embossc'],
            ['--depfile-output', 'a.h', 'embossc'],
            ['--depfile'],
            ['--depfile-output'],
            ['--depfile', 'a.d', '--depfile-output', 'a.h'],
        ]
        for argv in invalid_invocations:
            with self.subTest(argv=argv):
                stderr = io.StringIO()
                with contextlib.redirect_stderr(stderr):
                    exit_code = embossc_runner.run(argv)
                self.assertNotEqual(exit_code, 0)
                self.assertTrue(stderr.getvalue().strip())


if __name__ == '__main__':
    unittest.main()
