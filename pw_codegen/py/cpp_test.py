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
"""Tests for pw_codegen.cpp."""

import unittest

from pw_codegen import OutputFile, cpp


class CppIdentifiersTest(unittest.TestCase):
    """Tests C++ reserved word sets, validation, and identifier escaping."""

    def test_sets_partition(self) -> None:
        self.assertEqual(set(), cpp.KEYWORDS & cpp.STDLIB_MACROS)
        self.assertEqual(cpp.RESERVED_WORDS, cpp.KEYWORDS | cpp.STDLIB_MACROS)

    def test_keywords_and_macros(self) -> None:
        for word in ("alignas", "class", "consteval", "contract_assert", "xor"):
            self.assertIn(word, cpp.KEYWORDS)
            self.assertIn(word, cpp.RESERVED_WORDS)
        for macro in ("EOF", "NULL", "errno", "INT32_MAX", "stdout"):
            self.assertIn(macro, cpp.STDLIB_MACROS)
            self.assertIn(macro, cpp.RESERVED_WORDS)

    def test_is_identifier(self) -> None:
        self.assertTrue(cpp.is_identifier("my_var"))
        self.assertTrue(cpp.is_identifier("_leading"))
        self.assertTrue(cpp.is_identifier("MyEnum2"))
        self.assertFalse(cpp.is_identifier(""))
        self.assertFalse(cpp.is_identifier("2bad"))
        self.assertFalse(cpp.is_identifier("bad-name"))
        self.assertFalse(cpp.is_identifier("my::ns"))
        self.assertFalse(cpp.is_identifier("class"))
        self.assertFalse(cpp.is_identifier("errno"))
        self.assertFalse(cpp.is_identifier("EOF"))

    def test_fix_identifier(self) -> None:
        self.assertEqual(cpp.fix_identifier("normal_name"), "normal_name")
        self.assertEqual(cpp.fix_identifier("class"), "class_")
        self.assertEqual(cpp.fix_identifier("errno"), "errno_")
        self.assertEqual(cpp.fix_identifier("Message"), "Message")
        self.assertEqual(
            cpp.fix_identifier("Message", ("Fields", "Message")), "Message_"
        )

    def test_fix_enum_value_name(self) -> None:
        self.assertEqual(cpp.fix_enum_value_name("OK"), "OK")
        self.assertEqual(cpp.fix_enum_value_name("int"), "int")
        self.assertEqual(cpp.fix_enum_value_name("EOF"), "EOF_")
        self.assertEqual(cpp.fix_enum_value_name("eof"), "eof_")
        self.assertEqual(
            cpp.fix_enum_value_name("fields", {"FIELDS"}), "fields_"
        )
        self.assertEqual(
            cpp.fix_enum_value_name("message", ("Fields", "Message")), "message"
        )

    def test_constant_style(self) -> None:
        self.assertEqual(cpp.constant_style("A"), "kA")
        self.assertEqual(cpp.constant_style("IO_ERROR"), "kIoError")
        self.assertEqual(cpp.constant_style("HTTP2_ERROR"), "kHttp2Error")
        self.assertEqual(cpp.constant_style("V1_2"), "kV12")
        self.assertEqual(cpp.constant_style("my_field"), "kMyField")


class CppIntLiteralTest(unittest.TestCase):
    """Tests C++ integer types and literal formatting."""

    def test_int_types(self) -> None:
        self.assertEqual(cpp.INT_TYPES["int8"], ("int8_t", -128, 127))
        self.assertEqual(cpp.INT_TYPES["uint8"], ("uint8_t", 0, 255))
        self.assertEqual(
            cpp.INT_TYPES["int64"], ("int64_t", -(2**63), 2**63 - 1)
        )
        self.assertEqual(cpp.INT_TYPES["uint64"], ("uint64_t", 0, 2**64 - 1))

    def test_literals(self) -> None:
        cases = (
            ("int8", -128, "-128"),
            ("int8", 127, "127"),
            ("int32", 0, "0"),
            ("int32", 2**31 - 1, "2147483647"),
            ("int32", -(2**31 - 1), "-2147483647"),
            ("int32", -(2**31), "-2147483648ll"),
            ("int64", 2**40, "1099511627776ll"),
            ("int64", -(2**63), "(-9223372036854775807ll - 1)"),
            ("uint32", 42, "42"),
            ("uint32", 2**31, "2147483648u"),
            ("uint32", 2**32 - 1, "4294967295u"),
            ("uint64", 2**32, "4294967296ull"),
            ("uint64", 2**64 - 1, "18446744073709551615ull"),
        )
        for int_type, value, expected in cases:
            with self.subTest(int_type=int_type, value=value):
                self.assertEqual(cpp.int_literal(value, int_type), expected)

    def test_invalid_type_or_range(self) -> None:
        with self.assertRaisesRegex(ValueError, "Unsupported integer type"):
            cpp.int_literal(0, "int128")
        with self.assertRaisesRegex(ValueError, "out of range"):
            cpp.int_literal(256, "uint8")
        with self.assertRaisesRegex(ValueError, "out of range"):
            cpp.int_literal(-1, "uint32")
        with self.assertRaisesRegex(ValueError, "out of range"):
            cpp.int_literal(True, "int32")
        with self.assertRaisesRegex(ValueError, "out of range"):
            cpp.int_literal(1.5, "int32")  # type: ignore[arg-type]


class CppScalarLiteralTest(unittest.TestCase):
    """Tests C++ boolean, floating-point, and character literals."""

    def test_bool_literal(self) -> None:
        """Verifies C++ boolean literal formatting."""
        self.assertEqual(cpp.bool_literal(True), "true")
        self.assertEqual(cpp.bool_literal(False), "false")

    def test_float_literal(self) -> None:
        """Verifies 32-bit C++ float literals, non-finites, and bounds."""
        self.assertEqual(cpp.float_literal(2.5), "2.5f")
        self.assertEqual(cpp.float_literal(-0.0), "-0.0f")
        self.assertEqual(cpp.float_literal(0), "0.0f")
        self.assertEqual(
            cpp.float_literal(float("nan")),
            "std::numeric_limits<float>::quiet_NaN()",
        )
        self.assertEqual(
            cpp.float_literal(float("inf")),
            "std::numeric_limits<float>::infinity()",
        )
        self.assertEqual(
            cpp.float_literal(float("-inf")),
            "-std::numeric_limits<float>::infinity()",
        )
        self.assertEqual(
            cpp.float_literal(3.4028234663852886e38),
            "3.4028234663852886e+38f",
        )
        for overflow_f32 in (1e300, -1e300, 3.4028236e38, -3.4028236e38):
            with self.subTest(overflow_f32=overflow_f32):
                with self.assertRaises(ValueError):
                    cpp.float_literal(overflow_f32)
        with self.assertRaises(ValueError):
            cpp.float_literal(10**400)

    def test_double_literal(self) -> None:
        """Verifies C++ double literals, non-finites, and bounds."""
        self.assertEqual(cpp.double_literal(3.14), "3.14")
        self.assertEqual(cpp.double_literal(-0.0), "-0.0")
        self.assertEqual(cpp.double_literal(-42), "-42.0")
        self.assertEqual(
            cpp.double_literal(float("nan")),
            "std::numeric_limits<double>::quiet_NaN()",
        )
        self.assertEqual(
            cpp.double_literal(float("inf")),
            "std::numeric_limits<double>::infinity()",
        )
        self.assertEqual(
            cpp.double_literal(float("-inf")),
            "-std::numeric_limits<double>::infinity()",
        )
        with self.assertRaises(ValueError):
            cpp.double_literal(10**400)

    def test_char_literal(self) -> None:
        """Verifies C++ single-character literal escaping and validation."""
        self.assertEqual(cpp.char_literal("a"), "'a'")
        self.assertEqual(cpp.char_literal(" "), "' '")
        self.assertEqual(cpp.char_literal("~"), "'~'")
        self.assertEqual(cpp.char_literal('"'), "'\"'")
        self.assertEqual(cpp.char_literal(b"Z"), "'Z'")
        self.assertEqual(cpp.char_literal("'"), r"'\''")
        self.assertEqual(cpp.char_literal("\\"), r"'\\'")
        self.assertEqual(cpp.char_literal("\a"), r"'\a'")
        self.assertEqual(cpp.char_literal("\b"), r"'\b'")
        self.assertEqual(cpp.char_literal("\f"), r"'\f'")
        self.assertEqual(cpp.char_literal("\n"), r"'\n'")
        self.assertEqual(cpp.char_literal("\r"), r"'\r'")
        self.assertEqual(cpp.char_literal("\t"), r"'\t'")
        self.assertEqual(cpp.char_literal("\v"), r"'\v'")
        self.assertEqual(cpp.char_literal("\0"), r"'\x00'")
        self.assertEqual(cpp.char_literal(b"\x00"), r"'\x00'")
        self.assertEqual(cpp.char_literal(b"\x1f"), r"'\x1f'")
        self.assertEqual(cpp.char_literal(b"\x20"), "' '")
        self.assertEqual(cpp.char_literal(b"\x7e"), "'~'")
        self.assertEqual(cpp.char_literal(b"\x7f"), r"'\x7f'")
        self.assertEqual(cpp.char_literal(b"\xff"), r"'\xff'")
        for invalid in ("", "ab", b"", b"ab", "é"):
            with self.subTest(invalid=invalid):
                with self.assertRaises(ValueError):
                    cpp.char_literal(invalid)


class CppStringLiteralTest(unittest.TestCase):
    """Tests C++ string and byte literal escaping."""

    def test_basic_string(self) -> None:
        """Verifies basic C++ string literals."""
        self.assertEqual(cpp.string_literal(""), '""')
        self.assertEqual(cpp.string_literal("hello"), '"hello"')
        self.assertEqual(cpp.string_literal(b"\x1f ~\x7f"), r'"\x1f ~\x7f"')

    def test_escapes(self) -> None:
        self.assertEqual(
            cpp.string_literal("hello\nworld\r\t\\"),
            r'"hello\nworld\r\t\\"',
        )
        self.assertEqual(cpp.string_literal('"quoted"'), r'"\"quoted\""')
        self.assertEqual(cpp.string_literal("\a\b\f\v"), r'"\a\b\f\v"')

    def test_bytes_and_utf8(self) -> None:
        self.assertEqual(cpp.string_literal(b"\x00\xff"), r'"\x00\xff"')
        self.assertEqual(cpp.string_literal(b"hello"), '"hello"')
        self.assertEqual(cpp.string_literal("é"), r'"\xc3\xa9"')

    def test_mixed_hex_and_ascii(self) -> None:
        self.assertEqual(cpp.string_literal(b"\xff\xfea"), r'"\xff\xfe""a"')
        self.assertEqual(cpp.string_literal(b"\xff\xfeF"), r'"\xff\xfe""F"')
        self.assertEqual(cpp.string_literal(b"\xff\xfe0"), r'"\xff\xfe""0"')
        self.assertEqual(cpp.string_literal(b"\xff\xfeg"), r'"\xff\xfeg"')
        self.assertEqual(cpp.string_literal(b"\xff\xfeG"), r'"\xff\xfeG"')
        self.assertEqual(cpp.string_literal(b"\xff\na"), r'"\xff\na"')

    def test_repeated_question_marks(self) -> None:
        self.assertEqual(cpp.string_literal("?"), '"?"')
        self.assertEqual(cpp.string_literal("What?"), '"What?"')
        self.assertEqual(cpp.string_literal("??-"), r'"?\?-"')
        self.assertEqual(cpp.string_literal("???/"), r'"?\?\?/"')
        self.assertEqual(cpp.string_literal(b"?\xff?"), r'"?\xff?"')
        self.assertEqual(cpp.string_literal(b'?"?'), r'"?\"?"')
        self.assertEqual(
            cpp.string_literal(b"\xe3??-/"),
            r'"\xe3?\?-/"',
        )
        self.assertEqual(
            cpp.string_literal(b"??\n??="),
            r'"?\?\n?\?="',
        )


class CppDocCommentTest(unittest.TestCase):
    """Tests C++ /// doc comment generation."""

    def test_doc_comment(self) -> None:
        self.assertEqual(list(cpp.doc_comment("")), [])
        self.assertEqual(
            list(cpp.doc_comment("First line.\n\nSecond line.", indent="  ")),
            ["  /// First line.", "  ///", "  /// Second line."],
        )
        self.assertEqual(
            list(cpp.doc_comment("C:\\path\\file")),
            ["/// C:\\path\\file"],
        )

    def test_trailing_backslash_rejected(self) -> None:
        for doc in ("C:\\", "first\\\nsecond", "trailing space\\ "):
            with self.subTest(doc=doc):
                with self.assertRaisesRegex(ValueError, "backslash"):
                    list(cpp.doc_comment(doc))


class CppByteArrayTest(unittest.TestCase):
    """Tests C++ std::byte and uint8_t initializer formatting."""

    def test_single_line(self) -> None:
        self.assertEqual(cpp.byte_array(b""), "{}")
        self.assertEqual(
            cpp.byte_array(b"\x01\x0a\xff"),
            "{std::byte{0x01}, std::byte{0x0a}, std::byte{0xff}}",
        )
        self.assertEqual(
            cpp.byte_array(bytearray(b"\x01\x02")),
            "{std::byte{0x01}, std::byte{0x02}}",
        )
        self.assertEqual(
            cpp.byte_array(memoryview(b"\x0a\x0b")),
            "{std::byte{0x0a}, std::byte{0x0b}}",
        )

    def test_multiline_exact_and_remainder_chunks(self) -> None:
        self.assertEqual(cpp.byte_array(b"", bytes_per_line=4), "{}")
        self.assertEqual(
            cpp.byte_array(
                b"\x01\x02\x03\x04", bytes_per_line=2, indent="    "
            ),
            "{\n"
            "    std::byte{0x01}, std::byte{0x02},\n"
            "    std::byte{0x03}, std::byte{0x04},\n"
            "}",
        )
        self.assertEqual(
            cpp.byte_array(
                bytes(range(1, 11)), bytes_per_line=4, indent="    "
            ),
            "{\n"
            "    std::byte{0x01}, std::byte{0x02}, "
            "std::byte{0x03}, std::byte{0x04},\n"
            "    std::byte{0x05}, std::byte{0x06}, "
            "std::byte{0x07}, std::byte{0x08},\n"
            "    std::byte{0x09}, std::byte{0x0a},\n"
            "}",
        )

    def test_invalid_bytes_per_line(self) -> None:
        for bad in (0, -1):
            with self.subTest(bad=bad):
                with self.assertRaisesRegex(ValueError, "bytes_per_line"):
                    cpp.byte_array(b"\x01", bytes_per_line=bad)
                with self.assertRaisesRegex(ValueError, "bytes_per_line"):
                    cpp.uint8_array(b"\x01", bytes_per_line=bad)

    def test_uint8_array(self) -> None:
        """Verifies C++ uint8_t initializer list formatting."""
        self.assertEqual(cpp.uint8_array(b""), "{}")
        self.assertEqual(
            cpp.uint8_array(b"\x00\x01\xfe\xff"),
            "{0x00, 0x01, 0xfe, 0xff}",
        )
        self.assertEqual(
            cpp.uint8_array(bytearray(b"\x01\x02")),
            "{0x01, 0x02}",
        )
        self.assertEqual(
            cpp.uint8_array(memoryview(b"\xfe\xff")),
            "{0xfe, 0xff}",
        )
        self.assertEqual(
            cpp.uint8_array(b"\x01\x02\x03", bytes_per_line=2, indent="  "),
            "{\n  0x01, 0x02,\n  0x03,\n}",
        )


class CppStructureTest(unittest.TestCase):
    """Tests C++ #include sorting and namespace helpers."""

    def test_includes_sorting_and_grouping(self) -> None:
        """Verifies include grouping, sorting, and comment merging."""
        self.assertEqual(cpp.includes([]), [])
        self.assertEqual(
            cpp.includes(
                [
                    '"pw_foo/z.h"',
                    "<cstdint>",
                    '#include "pw_foo/a.h"',
                    "#include <array>",
                    "<cstdint>",
                ]
            ),
            [
                "#include <array>",
                "#include <cstdint>",
                "",
                '#include "pw_foo/a.h"',
                '#include "pw_foo/z.h"',
            ],
        )
        self.assertEqual(
            cpp.includes(['"b.h"', '"a.h"']),
            ['#include "a.h"', '#include "b.h"'],
        )
        self.assertEqual(
            cpp.includes(["<vector>", "<array>"]),
            ["#include <array>", "#include <vector>"],
        )
        self.assertEqual(
            cpp.includes(
                [
                    '"pw_protobuf/internal/codegen.h"  // IWYU pragma: export',
                    '"pw_protobuf/internal/codegen.h"',
                    '"pw_assert/assert.h"',
                ]
            ),
            [
                '#include "pw_assert/assert.h"',
                '#include "pw_protobuf/internal/codegen.h"  '
                "// IWYU pragma: export",
            ],
        )
        self.assertEqual(
            cpp.includes(
                [
                    "<cstdint>",
                    "#include <cstdint> // IWYU pragma: keep",
                    "<array>",
                    '"a.h"',
                    '#include "a.h" // IWYU pragma: export',
                    '"a.h"  // IWYU pragma: export',
                ]
            ),
            [
                "#include <array>",
                "#include <cstdint>  // IWYU pragma: keep",
                "",
                '#include "a.h"  // IWYU pragma: export',
            ],
        )

    def test_includes_invalid_rejected(self) -> None:
        """Verifies invalid #include inputs and conflicting comments raise."""
        for bad in (
            "foo.h",
            "<unclosed.h",
            '"unclosed.h',
            '""',
            "<>",
            '"" // comment',
            '"" trailing',
            '"a.h" trailing',
            "<a.h> trailing",
            '"a.h" /* keep */',
            '#included "a.h"',
            '"a.h"\n#include "b.h"',
            '"a.h" // keep\n#include "b.h"',
            "<a.h> // keep\r\n<b.h>",
        ):
            with self.subTest(bad=bad):
                with self.assertRaisesRegex(
                    ValueError, "Invalid C\\+\\+ #include"
                ):
                    cpp.includes([bad])

        with self.assertRaisesRegex(ValueError, "Conflicting comments"):
            cpp.includes(
                [
                    '"a.h"  // IWYU pragma: keep',
                    '"a.h"  // IWYU pragma: export',
                ]
            )
        with self.assertRaisesRegex(ValueError, "Conflicting comments"):
            cpp.includes(["<cstdint> // keep", "<cstdint> // export"])

    def test_namespace_open_close(self) -> None:
        self.assertEqual(cpp.namespace_open("pw::foo"), "namespace pw::foo {")
        self.assertEqual(cpp.namespace_open("::pw::foo"), "namespace pw::foo {")
        self.assertEqual(
            cpp.namespace_close("::pw::foo"), "}  // namespace pw::foo"
        )
        for empty in ("", "::"):
            with self.assertRaisesRegex(ValueError, "cannot be empty"):
                cpp.namespace_open(empty)

    def test_namespace_context_manager(self) -> None:
        out = OutputFile("test.h")
        out.write_line("#pragma once")
        with cpp.namespace(out, "::pw::foo"):
            out.write_line("struct Bar {};")
        self.assertEqual(
            out.content(),
            "#pragma once\n"
            "\n"
            "namespace pw::foo {\n"
            "\n"
            "struct Bar {};\n"
            "\n"
            "}  // namespace pw::foo\n",
        )

        compact = OutputFile("compact.h")
        with cpp.namespace(compact, "pw", padding=False):
            compact.write_line("int x;")
        self.assertEqual(
            compact.content(),
            "namespace pw {\nint x;\n}  // namespace pw\n",
        )

        global_ns = OutputFile("global.h")
        with cpp.namespace(global_ns, ""):
            global_ns.write_line("int y;")
        with cpp.namespace(global_ns, None):
            global_ns.write_line("int z;")
        self.assertEqual(global_ns.content(), "int y;\nint z;\n")


if __name__ == "__main__":
    unittest.main()
