// Copyright 2023 The Pigweed Authors
//
// Licensed under the Apache License, Version 2.0 (the "License"); you may not
// use this file except in compliance with the License. You may obtain a copy of
// the License at
//
//     https://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
// WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
// License for the specific language governing permissions and limitations under
// the License.

//! The `pw_format` crate provides format string parsing and formatting utilities to:
//! * Parse and syntax-check format strings (`printf` and `core::fmt`).
//! * Understand format string argument types at compile time in proc macros.
//! * Format dynamic values according to format strings at runtime.
//!
//! `pw_format` is written against `std` and is not intended to be
//! used in an embedded on-device context. Some efficiency and memory is traded for a
//! more expressive interface that exposes the format string's syntax tree
//! to the API client.
//!
//! # Proc Macros
//!
//! The `macros` module provides infrastructure for implementing proc macros
//! that take format strings as arguments.
//!
//! # Parsing Example
//!
//! ```
//! use pw_format::{
//!     Alignment, Argument, ConversionSpec, Flag, FormatFragment, FormatString,
//!     Length, MinFieldWidth, Precision, Primitive, Style,
//! };
//!
//! let format_string =
//!   FormatString::parse_printf("long double %+ 4.2Lf is %-03hd%%.").unwrap();
//!
//! assert_eq!(format_string, FormatString {
//!   fragments: vec![
//!       FormatFragment::Literal("long double ".to_string()),
//!       FormatFragment::Conversion(ConversionSpec {
//!           argument: Argument::None,
//!           fill: ' ',
//!           alignment: Alignment::None,
//!           flags: [Flag::ForceSign, Flag::SpaceSign].into_iter().collect(),
//!           min_field_width: MinFieldWidth::Fixed(4),
//!           precision: Precision::Fixed(2),
//!           length: Some(Length::LongDouble),
//!           primitive: Primitive::Float,
//!           style: Style::None,
//!       }),
//!       FormatFragment::Literal(" is ".to_string()),
//!       FormatFragment::Conversion(ConversionSpec {
//!           argument: Argument::None,
//!           fill: ' ',
//!           alignment: Alignment::Left,
//!           flags: [Flag::LeftJustify, Flag::LeadingZeros]
//!               .into_iter()
//!               .collect(),
//!           min_field_width: MinFieldWidth::Fixed(3),
//!           precision: Precision::None,
//!           length: Some(Length::Short),
//!           primitive: Primitive::Integer,
//!           style: Style::None,
//!       }),
//!       FormatFragment::Literal("%.".to_string()),
//!   ]
//! });
//! ```
//!
//! # Runtime Formatting Example
//!
//! ```
//! use pw_format::{Arg, FormatString, FormatStyle};
//!
//! let fmt = FormatString::parse_printf("Hello %s, code: 0x%04x!").unwrap();
//! let output = fmt.format(
//!     &[Arg::Str("world".to_string()), Arg::Uint(42)],
//!     FormatStyle::Printf,
//! );
//! assert_eq!(output, "Hello world, code: 0x002a!");
//! ```
//!
//! # Error Formatting Example
//!
//! When formatting strings with missing or mismatched arguments, custom error formatters
//! implementing [`FormatError`] can be supplied:
//!
//! ```
//! use pw_format::{Arg, ConversionSpec, FormatError, FormatString, FormatStyle};
//!
//! struct MyErrorFormatter;
//! impl FormatError for MyErrorFormatter {
//!     type Error = ();
//!     fn format_error(&self, spec: &ConversionSpec, _error: &()) -> String {
//!         format!("<[{} ERROR]>", spec.to_printf())
//!     }
//!     fn format_missing(&self, spec: &ConversionSpec) -> String {
//!         format!("<[{} MISSING]>", spec.to_printf())
//!     }
//!     fn format_type_error(&self, spec: &ConversionSpec, _arg: &Arg) -> String {
//!         format!("<[{} TYPE_ERROR]>", spec.to_printf())
//!     }
//! }
//!
//! let fmt = FormatString::parse_printf("Value: %d").unwrap();
//! let output = fmt.format_with_errors(&[], FormatStyle::Printf, &MyErrorFormatter);
//! assert_eq!(output, "Value: <[%d MISSING]>");
//! ```
#![deny(missing_docs)]

#[cfg(feature = "proc_macro")]
pub mod macros;

mod core_fmt;
mod format_string;
mod parser_util;
mod printf;

pub use format_string::{
    Alignment, Arg, Argument, ConversionSpec, Flag, FormatError, FormatFragment, FormatString,
    FormatStyle, FormatValueError, Ilp32Platform, Length, Llp64Platform, Lp64Platform,
    MinFieldWidth, NestedDomain, NestedTokenSpec, NestedTokenValue, PlatformTypes, PointerInt,
    Precision, Primitive, SignedInt, SimpleNestedDomain, Style, UnsignedInt, MAX_FIELD_LEN,
};
pub use printf::{canonicalize_domain, canonicalize_domain_cow};

#[cfg(test)]
mod tests;
