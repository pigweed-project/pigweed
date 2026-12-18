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
"""Tests for pw_protobuf C++ header code generation."""

from pathlib import Path
import tempfile
import unittest

from google.protobuf import descriptor_pb2, text_format

from pw_protobuf import codegen_pwpb, options as pwpb_options


class CodegenPwpbTest(unittest.TestCase):
    """Tests generated .pwpb.h header contents."""

    def test_exports_internal_codegen_header(self) -> None:
        """Verifies .pwpb.h headers export pw_protobuf/internal/codegen.h."""
        field_proto = descriptor_pb2.FieldDescriptorProto
        proto_file = descriptor_pb2.FileDescriptorProto(
            name='pkg/test.proto',
            package='pkg',
            syntax='proto3',
            message_type=[
                descriptor_pb2.DescriptorProto(
                    name='TestMessage',
                    field=[
                        field_proto(
                            name='value',
                            number=1,
                            label=field_proto.LABEL_OPTIONAL,
                            type=field_proto.TYPE_UINT32,
                        ),
                    ],
                ),
            ],
        )
        options = codegen_pwpb.GeneratorOptions(
            oneof_callbacks=True,
            exclude_legacy_snake_case_field_name_enums=True,
            suppress_legacy_namespace=False,
        )
        output_files = codegen_pwpb.process_proto_file(proto_file, [], options)
        if output_files is None:
            self.fail('Expected process_proto_file to return output files')
        files = list(output_files)
        self.assertEqual(len(files), 1)
        self.assertEqual(files[0].name(), 'pkg/test.pwpb.h')
        self.assertIn(
            '#include "pw_protobuf/internal/codegen.h"  // IWYU pragma: export',
            files[0].content().splitlines(),
        )

    def test_repeated_sfixed64_encoder_methods(self) -> None:
        """Verifies repeated sfixed64 uses Write{Packed,Repeated}Sfixed64."""
        field_proto = descriptor_pb2.FieldDescriptorProto
        proto_file = descriptor_pb2.FileDescriptorProto(
            name='pkg/test.proto',
            package='pkg',
            syntax='proto3',
            message_type=[
                descriptor_pb2.DescriptorProto(
                    name='TestMessage',
                    field=[
                        field_proto(
                            name='values',
                            number=1,
                            label=field_proto.LABEL_REPEATED,
                            type=field_proto.TYPE_SFIXED64,
                        ),
                    ],
                ),
            ],
        )
        options = codegen_pwpb.GeneratorOptions(
            oneof_callbacks=True,
            exclude_legacy_snake_case_field_name_enums=True,
            suppress_legacy_namespace=False,
        )
        output_files = codegen_pwpb.process_proto_file(proto_file, [], options)
        if output_files is None:
            self.fail('Expected process_proto_file to return output files')
        content = list(output_files)[0].content()
        self.assertIn('WritePackedSfixed64', content)
        self.assertIn('WriteRepeatedSfixed64', content)
        self.assertNotIn('WritePackedSfixed4', content)
        self.assertNotIn('WriteRepeatedSfixed4', content)


class OptionsTest(unittest.TestCase):
    """Tests options file parsing for .pwpb_options and .options files."""

    @staticmethod
    def _load_file(filename: str, content: str) -> pwpb_options.ParsedOptions:
        with tempfile.TemporaryDirectory() as tmpdir:
            path = Path(tmpdir) / filename
            path.write_text(content, encoding='utf-8')
            parsed: pwpb_options.ParsedOptions = []
            pwpb_options.load_options_from(parsed, path)
            return parsed

    def test_multiline_comment_stripped(self) -> None:
        parsed = self._load_file(
            'test.pwpb_options',
            '/*\n'
            ' * Commented out option:\n'
            'pkg.Msg.ignored max_size:99\n'
            ' */\n'
            'pkg.Msg.kept /* inline */ max_size:32\n',
        )
        self.assertEqual(
            pwpb_options.match_options('pkg.Msg.ignored', parsed).max_size, 0
        )
        self.assertEqual(
            pwpb_options.match_options('pkg.Msg.kept', parsed).max_size, 32
        )

    def test_pwpb_options_unknown_field_raises(self) -> None:
        with self.assertRaises(text_format.ParseError):
            self._load_file('test.pwpb_options', 'pkg.Msg.field max_siz:32\n')

    def test_pwpb_options_invalid_value_raises(self) -> None:
        with self.assertRaises(text_format.ParseError):
            self._load_file(
                'test.pwpb_options', 'pkg.Msg.field max_size:invalid\n'
            )

    def test_pwpb_options_single_token_line_raises(self) -> None:
        with self.assertRaises(text_format.ParseError):
            self._load_file('test.pwpb_options', 'pkg.Msg.field:max_size:32\n')

    def test_legacy_options_mixed_nanopb_and_pwpb_line(self) -> None:
        parsed = self._load_file(
            'test.options',
            'pkg.Msg.a max_size:32 type:FT_STATIC\n'
            'pkg.Msg.b type:FT_INLINE max_size:64\n'
            'pkg.Msg.c type:FT_CALLBACK\n',
        )
        self.assertEqual(
            pwpb_options.match_options('pkg.Msg.a', parsed).max_size, 32
        )
        self.assertEqual(
            pwpb_options.match_options('pkg.Msg.b', parsed).max_size, 64
        )
        self.assertEqual(
            pwpb_options.match_options('pkg.Msg.c', parsed).max_size, 0
        )

    def test_legacy_options_ignores_unparseable_lines(self) -> None:
        parsed = self._load_file(
            'test.options',
            'syntax = "proto3";\npkg.Msg.only_path\npkg.Msg.a max_size:16\n',
        )
        self.assertEqual(
            pwpb_options.match_options('pkg.Msg.a', parsed).max_size, 16
        )


if __name__ == '__main__':
    unittest.main()
