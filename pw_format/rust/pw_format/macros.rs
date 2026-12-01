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

//! The `macro` module provides helpers that simplify writing proc macros
//! that take format strings and arguments.  This is accomplished with three
//! main constructs:
//! * [`FormatAndArgsFlavor`]: A struct that implements [syn::parse::Parse] to
//!   parse a format string and its following arguments.
//! * [`FormatMacroGenerator`]: A trait used to implement the macro specific
//!   logic to generate code.
//! * [`generate`]: A function to handle the execution of the proc macro by
//!   calling into a [FormatMacroGenerator].
//!
//! Additionally [`PrintfFormatMacroGenerator`] trait and [`generate_printf`]
//! function are provided to help when implementing generators that need to
//! produce `printf` style format strings as part of their code generation.
//!
//! ## Example
//!
//! An example of implementing a proc macro is provided in the
//! [pw_format_example_macro crate](https://pigweed.googlesource.com/pigweed/pigweed/+/refs/heads/main/pw_format/rust/pw_format_example_macro.rs)
//!
//!

use core::marker::PhantomData;
use std::collections::VecDeque;

use proc_macro2::Ident;
use quote::{format_ident, quote, ToTokens};
use syn::parse::{Parse, ParseStream};
use syn::punctuated::Punctuated;
use syn::spanned::Spanned;
use syn::{Expr, ExprCast, LitStr, Token};

use crate::{
    ConversionSpec, Flag, FormatFragment, FormatString, Length, MinFieldWidth, NestedDomain,
    NestedTokenSpec, NestedTokenValue, Precision, Primitive, SimpleNestedDomain, Style,
};

mod keywords {
    syn::custom_keyword!(PW_FMT_CONCAT);
}

type TokenStream2 = proc_macro2::TokenStream;

/// An error occurring during proc macro evaluation.
///
/// In order to stay as flexible as possible to implementors of
/// [`FormatMacroGenerator`], the error is simply represented by a
/// string.
#[derive(Clone, Debug, PartialEq, Eq, Hash)]
pub struct Error {
    text: String,
}

impl core::fmt::Display for Error {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        f.write_str(&self.text)
    }
}

impl core::error::Error for Error {}

impl Error {
    /// Create a new proc macro evaluation error.
    #[must_use]
    pub fn new(text: impl Into<String>) -> Self {
        Self { text: text.into() }
    }
}

/// An alias for a [`core::result::Result`] with an [`Error`].
pub type Result<T> = core::result::Result<T, Error>;

/// Formatting parameters for any type.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub struct FormatParams {
    /// Style in which to print the corresponding argument.
    pub style: Style,

    /// Minimum field width.  (i.e. the `8` in `{:08x}`).
    pub min_field_width: Option<u32>,

    /// Zero padding.  (i.e. the existence of `0` in `{:08x}`).
    pub zero_padding: bool,

    /// Alternate syntax.  (i.e. the existence of `#` in `{:#08x}`).
    pub alternate_syntax: bool,
}

impl FormatParams {
    fn printf_format_trait(&self) -> Result<Ident> {
        match self.style {
            Style::None => Ok(format_ident!("PrintfFormatter")),
            Style::Hex => Ok(format_ident!("PrintfHexFormatter")),
            Style::UpperHex => Ok(format_ident!("PrintfUpperHexFormatter")),
            _ => Err(Error::new(format!(
                "formatting with {:?} style is unsupported",
                self.style
            ))),
        }
    }

    fn field_params(&self) -> String {
        let (zero_pad, min_field_width) = match self.min_field_width {
            None => ("", "".to_string()),
            Some(min_field_width) => (
                if self.zero_padding { "0" } else { "" },
                format!("{min_field_width}"),
            ),
        };

        let alternate_syntax = if self.alternate_syntax { "#" } else { "" };

        format!("{alternate_syntax}{zero_pad}{min_field_width}")
    }

    fn core_fmt_specifier(&self) -> Result<String> {
        // If no formatting options are needed, omit the `:`.
        if self.style == Style::None && self.min_field_width.is_none() {
            return Ok("{}".to_string());
        }

        let format = match self.style {
            Style::None => "",
            Style::Octal => "o",
            Style::Hex => "x",
            Style::UpperHex => "X",
            _ => {
                return Err(Error::new(format!(
                    "formatting with {:?} style is unsupported",
                    self.style
                )));
            }
        };

        let field_params = self.field_params();

        Ok(format!("{{:{field_params}{format}}}"))
    }
}

impl TryFrom<&ConversionSpec> for FormatParams {
    type Error = Error;
    fn try_from(spec: &ConversionSpec) -> core::result::Result<Self, Self::Error> {
        let min_field_width = match spec.min_field_width {
            MinFieldWidth::None => None,
            MinFieldWidth::Fixed(len) => Some(len),
            MinFieldWidth::Variable => {
                return Err(Error::new(
                    "Variable width '*' string formats are not supported.",
                ));
            }
        };

        Ok(FormatParams {
            style: spec.style,
            min_field_width,
            zero_padding: spec.flags.contains(&Flag::LeadingZeros),
            alternate_syntax: spec.flags.contains(&Flag::AlternateSyntax),
        })
    }
}

/// Implemented for testing through the pw_format_test_macros crate.
impl ToTokens for FormatParams {
    fn to_tokens(&self, tokens: &mut proc_macro2::TokenStream) {
        let style = self.style;
        let min_field_width = match self.min_field_width {
            None => quote! {None},
            Some(val) => quote! {Some(#val)},
        };
        let zero_padding = self.zero_padding;
        let alternate_syntax = self.alternate_syntax;

        quote! {
            pw_format::macros::FormatParams {
                style: #style,
                min_field_width: #min_field_width,
                zero_padding: #zero_padding,
                alternate_syntax: #alternate_syntax,
            }
        }
        .to_tokens(tokens)
    }
}

/// A code generator for implementing a `pw_format` style macro.
///
/// This trait serves as the primary interface between `pw_format` and a
/// proc macro using it to implement format string and argument parsing.  When
/// evaluating the proc macro and generating code, [`generate`] will make
/// repeated calls to [`string_fragment`](FormatMacroGenerator::string_fragment)
/// and the conversion functions.  These calls will be made in the order they
/// appear in the format string.  After all fragments and conversions are
/// processed, [`generate`] will call
/// [`finalize`](FormatMacroGenerator::finalize).
///
/// For an example of implementing a `FormatMacroGenerator` see the
/// [pw_format_example_macro crate](https://pigweed.googlesource.com/pigweed/pigweed/+/refs/heads/main/pw_format/rust/pw_format_example_macro.rs).
pub trait FormatMacroGenerator {
    /// Called by [`generate`] at the end of code generation.
    ///
    /// Consumes `self` and returns the code to be emitted by the proc macro of
    /// and [`Error`].
    fn finalize(self) -> Result<TokenStream2>;

    /// Process a string fragment.
    ///
    /// A string fragment is a string of characters that appear in a format
    /// string.  This is different than a
    /// [`string_conversion`](FormatMacroGenerator::string_conversion) which is
    /// a string provided through a conversion specifier (i.e. `"%s"`).
    fn string_fragment(&mut self, string: &str) -> Result<()>;

    /// Process an integer conversion.
    fn integer_conversion(
        &mut self,
        params: &FormatParams,
        signed: bool,
        type_width: u8, // This should probably be an enum
        expression: Arg,
    ) -> Result<()>;

    /// Process a string conversion.
    ///
    /// See [`string_fragment`](FormatMacroGenerator::string_fragment) for a
    /// disambiguation between that function and this one.
    fn string_conversion(&mut self, expression: Arg) -> Result<()>;

    /// Process a character conversion.
    fn char_conversion(&mut self, expression: Arg) -> Result<()>;

    /// Process a dynamically-typed conversion.
    fn dynamic_conversion(&mut self, _expression: Arg, _params: &FormatParams) -> Result<()> {
        Err(Error::new("dynamic conversion (%v) not supported"))
    }
}

/// An argument to a `pw_format` backed macro.
///
/// `pw_format` backed macros have special case recognition of type casts
/// (`value as ty`) in order to annotate a type for typeless printing w/o
/// relying on experimental features.  If an argument is given in that form,
/// it will be represented as an [`Arg::ExprCast`] here.  Otherwise it will
/// be an [`Arg::Expr`].
#[derive(Clone, Debug)]
pub enum Arg {
    /// An argument that is a type cast expression.
    ExprCast(ExprCast),
    /// An argument that is an expression.
    Expr(Expr),
}

impl Arg {
    fn parse_expr(expr: Expr) -> syn::parse::Result<Self> {
        match expr.clone() {
            Expr::Cast(cast) => Ok(Self::ExprCast(cast)),

            // Expr::Casts may be wrapped in an Expr::Group or in unexplained
            // cases where macro expansion in the rust-analyzer VSCode plugin
            // may cause them to be wrapped in an Expr::Paren instead.
            Expr::Paren(paren) => Self::parse_expr(*paren.expr),
            Expr::Group(group) => Self::parse_expr(*group.expr),

            _ => Ok(Self::Expr(expr)),
        }
    }
}

impl Parse for Arg {
    fn parse(input: ParseStream) -> syn::parse::Result<Self> {
        Self::parse_expr(input.parse::<Expr>()?)
    }
}

impl ToTokens for Arg {
    fn to_tokens(&self, tokens: &mut TokenStream2) {
        match self {
            Self::Expr(expr) => expr.to_tokens(tokens),
            Self::ExprCast(cast) => cast.to_tokens(tokens),
        }
    }
}

/// A trait for parsing a string into a [`FormatString`].
pub trait FormatStringParser {
    /// Parse `format_string` and return the results as a `[FormatString]`.
    fn parse_format_string(format_string: &str) -> core::result::Result<FormatString, String>;
}

/// An implementation of [`FormatStringParser`] that parses `printf` style format strings.
#[derive(Debug)]
pub struct PrintfFormatStringParser;
impl FormatStringParser for PrintfFormatStringParser {
    fn parse_format_string(format_string: &str) -> core::result::Result<FormatString, String> {
        FormatString::parse_printf(format_string)
    }
}

/// An implementation of [`FormatStringParser`] that parses `core::fmt` style format strings.
#[derive(Debug)]
pub struct CoreFmtFormatStringParser;
impl FormatStringParser for CoreFmtFormatStringParser {
    fn parse_format_string(format_string: &str) -> core::result::Result<FormatString, String> {
        FormatString::parse_core_fmt(format_string)
    }
}

/// A parsed format string and its arguments.
///
/// To parse a `FormatAndArgs`, use the [`FormatAndArgsFlavor`] variant which
/// is generic over [`FormatStringParser`] to allow parsing either `printf` or
/// `core::fmt` style format strings.
///
/// Arguments are parsed according to the pattern:
/// `($format_string:literal, $($args:expr),*)`
///
/// To support uses where format strings need to be built by macros at compile
/// time, the format string can be specified as a set of string literals
/// separated by the custom `PW_FMT_CONCAT` keyword.
#[derive(Debug)]
pub struct FormatAndArgs {
    format_string: LitStr,
    parsed: FormatString,
    args: VecDeque<Arg>,
}

/// A variant of [`FormatAndArgs`] that is generic over format string flavor.
///
/// `FormatAndArgsFlavor` implements [`syn::parse::Parse`] for its specified
/// format string flavor.  Instantiate `FormatAndArgsFlavor` with either
/// [`PrintfFormatStringParser`] or [`CoreFmtFormatStringParser`] to specify
/// which format string flavor should be used.
///
/// `FormatAndArgsFlavor` trivially converts into [`FormatAndArgs`] with the
/// [`From`] trait.
#[derive(Debug)]
pub struct FormatAndArgsFlavor<T: FormatStringParser> {
    format_and_args: FormatAndArgs,
    phantom: PhantomData<T>,
}

impl<T: FormatStringParser> From<FormatAndArgsFlavor<T>> for FormatAndArgs {
    fn from(val: FormatAndArgsFlavor<T>) -> Self {
        val.format_and_args
    }
}

impl<T: FormatStringParser> Parse for FormatAndArgsFlavor<T> {
    fn parse(input: ParseStream) -> syn::parse::Result<Self> {
        let punctuated =
            Punctuated::<LitStr, keywords::PW_FMT_CONCAT>::parse_separated_nonempty(input)?;
        let span = punctuated.span();
        let format_string = LitStr::new(
            &punctuated.into_iter().fold(String::new(), |mut acc, s| {
                acc.push_str(&s.value());
                acc
            }),
            span,
        );

        let args = if input.is_empty() {
            // If there are no more tokens, no arguments were specified.
            VecDeque::new()
        } else {
            // Eat the `,` following the format string.
            input.parse::<Token![,]>()?;

            let punctuated = Punctuated::<Arg, Token![,]>::parse_terminated(input)?;
            punctuated.into_iter().collect()
        };

        let parsed = T::parse_format_string(&format_string.value()).map_err(|e| {
            syn::Error::new_spanned(
                format_string.to_token_stream(),
                format!("Error parsing format string {e}"),
            )
        })?;

        Ok(FormatAndArgsFlavor {
            format_and_args: FormatAndArgs {
                format_string,
                parsed,
                args,
            },
            phantom: PhantomData,
        })
    }
}

// Grab the next argument returning a descriptive error if no more args are left.
fn next_arg(spec: &ConversionSpec, args: &mut VecDeque<Arg>) -> Result<Arg> {
    args.pop_front()
        .ok_or_else(|| Error::new(format!("No argument given for {spec:?}")))
}

/// Returns an error if the conversion specifier uses variable width or precision.
fn validate_no_variable_width_or_precision(spec: &ConversionSpec, type_name: &str) -> Result<()> {
    // TODO: b/281862660 - Support Width::Variable and Precision::Variable.
    if spec.min_field_width == MinFieldWidth::Variable {
        return Err(Error::new(format!(
            "Variable width '*' {type_name} formats are not supported.",
        )));
    }

    if spec.precision == Precision::Variable {
        return Err(Error::new(format!(
            "Variable precision '*' {type_name} formats are not supported.",
        )));
    }

    Ok(())
}

// Handle a single format conversion specifier (i.e. `%08x`).  Grabs the
// necessary arguments for the specifier from `args` and generates code
// to marshal the arguments into the buffer declared in `_tokenize_to_buffer`.
// Returns an error if args is too short or if a format specifier is unsupported.
fn handle_conversion(
    generator: &mut dyn FormatMacroGenerator,
    spec: &ConversionSpec,
    args: &mut VecDeque<Arg>,
) -> Result<()> {
    match spec.primitive {
        Primitive::Integer | Primitive::Unsigned => {
            validate_no_variable_width_or_precision(spec, "integer")?;

            if spec.style == Style::Binary {
                return Err(Error::new("Binary output style is not supported."));
            }

            let arg = next_arg(spec, args)?;
            let bits = match spec.length.unwrap_or(Length::Long) {
                Length::Char => 8,
                Length::Short => 16,
                Length::Long => 32,
                Length::LongLong | Length::IntMax => 64,
                Length::Size | Length::PointerDiff => 32,
                Length::LongDouble => {
                    return Err(Error::new(
                        "Long double length parameter invalid for integer formats",
                    ));
                }
            };
            let params = spec.try_into()?;

            generator.integer_conversion(&params, spec.primitive == Primitive::Integer, bits, arg)
        }
        Primitive::String => {
            validate_no_variable_width_or_precision(spec, "string")?;

            let arg = next_arg(spec, args)?;
            generator.string_conversion(arg)
        }
        Primitive::Character => {
            validate_no_variable_width_or_precision(spec, "character")?;

            let arg = next_arg(spec, args)?;
            generator.char_conversion(arg)
        }

        Primitive::Dynamic => {
            validate_no_variable_width_or_precision(spec, "dynamic")?;

            let arg = next_arg(spec, args)?;
            let params = spec.try_into()?;
            generator.dynamic_conversion(arg, &params)
        }

        Primitive::Float => {
            // TODO: b/281862328 - Support floating point numbers.
            Err(Error::new("Floating point numbers are not supported."))
        }

        // TODO: b/281862333 - Support pointers.
        Primitive::Pointer => Err(Error::new("Pointer types are not supported.")),
    }
}

const NESTED_TOKEN_HEX_WIDTH: u32 = 8;
const NESTED_TOKEN_DEC_WIDTH: u32 = 10;

fn nested_token_conversion_spec(width: u32, primitive: Primitive, style: Style) -> ConversionSpec {
    ConversionSpec {
        flags: [Flag::LeadingZeros].into_iter().collect(),
        min_field_width: MinFieldWidth::Fixed(width),
        primitive,
        style,
        ..Default::default()
    }
}

fn split_variable_token_conversion(s: &str) -> Result<(&str, ConversionSpec)> {
    if let Some(prefix) = s.strip_suffix("%010d") {
        Ok((
            prefix,
            nested_token_conversion_spec(NESTED_TOKEN_DEC_WIDTH, Primitive::Integer, Style::None),
        ))
    } else if let Some(prefix) = s.strip_suffix("%010u") {
        Ok((
            prefix,
            nested_token_conversion_spec(NESTED_TOKEN_DEC_WIDTH, Primitive::Unsigned, Style::None),
        ))
    } else if let Some(prefix) = s.strip_suffix("%08x") {
        Ok((
            prefix,
            nested_token_conversion_spec(NESTED_TOKEN_HEX_WIDTH, Primitive::Unsigned, Style::Hex),
        ))
    } else {
        Err(Error::new(format!(
            "Unsupported variable nested token specifier in \"{s}\""
        )))
    }
}

fn find_matching_brace(s: &str, open_pos: usize) -> Result<usize> {
    let tail = s
        .get(open_pos..)
        .ok_or_else(|| Error::new(format!("Unclosed domain brace in \"{s}\"")))?;
    let mut depth = 0usize;
    for (offset, ch) in tail.char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => {
                depth = depth.saturating_sub(1);
                if depth == 0 {
                    return Ok(open_pos + offset);
                }
            }
            _ => {}
        }
    }
    Err(Error::new(format!("Unclosed domain brace in \"{s}\"")))
}

fn find_top_level_char(s: &str, target: char) -> Option<usize> {
    let mut depth = 0usize;
    for (offset, ch) in s.char_indices() {
        match ch {
            '{' => depth += 1,
            '}' => depth = depth.saturating_sub(1),
            c if depth == 0 && c == target => return Some(offset),
            _ => {}
        }
    }
    None
}

fn emit_variable_segment(
    generator: &mut dyn FormatMacroGenerator,
    segment_with_ws: &str,
    args: &mut VecDeque<Arg>,
) -> Result<usize> {
    let trimmed = segment_with_ws.trim_end_matches(|c: char| matches!(c, ' ' | '\t'..='\r'));
    let (before_conv, spec) = split_variable_token_conversion(trimmed)?;
    generator.string_fragment(before_conv)?;
    handle_conversion(generator, &spec, args)?;
    Ok(trimmed.len())
}

fn handle_nested_token(
    generator: &mut dyn FormatMacroGenerator,
    token_spec: &NestedTokenSpec,
    args: &mut VecDeque<Arg>,
) -> Result<()> {
    let raw = token_spec.raw();
    // Purely literal nested tokens require no runtime arguments and can emit their
    // verbatim raw text directly (preserving exact radix, casing, whitespace, or base64 data).
    if !token_spec.domain.has_variable_token()
        && matches!(token_spec.token, NestedTokenValue::Literal(_))
    {
        return generator.string_fragment(raw);
    }

    let mut pos = 0usize;
    match &token_spec.domain {
        NestedDomain::VariableToken { .. } => {
            let domain_end = find_matching_brace(raw, token_spec.prefix.len_utf8())?;
            pos += emit_variable_segment(generator, &raw[..domain_end], args)?;
        }
        NestedDomain::BitField { low, high, .. } => {
            let open_pos = token_spec.prefix.len_utf8();
            let inner_start = open_pos + '{'.len_utf8();
            let domain_end = find_matching_brace(raw, open_pos)?;
            if matches!(low, SimpleNestedDomain::VariableToken { .. }) {
                let between = raw
                    .get(inner_start..domain_end)
                    .ok_or_else(|| Error::new(format!("Missing '/' in bit field \"{raw}\"")))?;
                let slash_rel = find_top_level_char(between, '/')
                    .ok_or_else(|| Error::new(format!("Missing '/' in bit field \"{raw}\"")))?;
                let slash_pos = inner_start + slash_rel;
                pos += emit_variable_segment(generator, &raw[pos..slash_pos], args)?;
            }
            if matches!(high, SimpleNestedDomain::VariableToken { .. }) {
                let comma_search = pos.max(inner_start);
                let after_low = raw
                    .get(comma_search..domain_end)
                    .ok_or_else(|| Error::new(format!("Missing ',' in bit field \"{raw}\"")))?;
                let comma_rel = find_top_level_char(after_low, ',')
                    .ok_or_else(|| Error::new(format!("Missing ',' in bit field \"{raw}\"")))?;
                let after_comma = comma_search + comma_rel + ','.len_utf8();
                generator.string_fragment(&raw[pos..after_comma])?;
                let consumed =
                    emit_variable_segment(generator, &raw[after_comma..domain_end], args)?;
                pos = after_comma + consumed;
            }
        }
        NestedDomain::Default | NestedDomain::Literal(_) | NestedDomain::LiteralToken { .. } => {}
    }

    let rest = &raw[pos..];
    match token_spec.token {
        NestedTokenValue::Literal(_) => generator.string_fragment(rest),
        NestedTokenValue::Variable => {
            let (before_outer_conv, outer_spec) = split_variable_token_conversion(rest)?;
            generator.string_fragment(before_outer_conv)?;
            handle_conversion(generator, &outer_spec, args)
        }
    }
}

/// Generate code for a `pw_format` style proc macro.
///
/// `generate` takes a [`FormatMacroGenerator`] and a [`FormatAndArgs`] struct
/// and uses them to produce the code output for a proc macro.
pub fn generate(
    mut generator: impl FormatMacroGenerator,
    format_and_args: FormatAndArgs,
) -> core::result::Result<TokenStream2, syn::Error> {
    let mut args = format_and_args.args;
    let mut errors = Vec::new();

    for fragment in format_and_args.parsed.fragments {
        let result = match fragment {
            FormatFragment::Conversion(spec) => handle_conversion(&mut generator, &spec, &mut args),
            FormatFragment::Literal(string) => generator.string_fragment(&string),
            FormatFragment::NestedToken(token_spec) => {
                handle_nested_token(&mut generator, &token_spec, &mut args)
            }
        };
        if let Err(e) = result {
            errors.push(syn::Error::new_spanned(
                format_and_args.format_string.to_token_stream(),
                e.text,
            ));
        }
    }

    if !errors.is_empty() {
        return Err(errors
            .into_iter()
            .reduce(|mut accumulated_errors, error| {
                accumulated_errors.combine(error);
                accumulated_errors
            })
            .expect("errors should not be empty"));
    }

    generator.finalize().map_err(|e| {
        syn::Error::new_spanned(format_and_args.format_string.to_token_stream(), e.text)
    })
}

/// A specialized generator for proc macros that produce `printf` style format strings.
///
/// For proc macros that need to translate a `pw_format` invocation into a
/// `printf` style format string, `PrintfFormatMacroGenerator` offers a
/// specialized form of [`FormatMacroGenerator`] that builds the format string
/// and provides it as an argument to
/// [`finalize`](PrintfFormatMacroGenerator::finalize).
///
/// In cases where a generator needs to override the conversion specifier it
/// can return it from its appropriate conversion method.  An example of using
/// this would be wanting to pass a Rust string directly to a `printf` call
/// over FFI.  In that case,
/// [`string_conversion`](PrintfFormatMacroGenerator::string_conversion) could
/// return `Ok(Some("%.*s".to_string()))` to allow both the length and string
/// pointer to be passed to `printf`.
pub trait PrintfFormatMacroGenerator {
    /// Called by [`generate_printf`] at the end of code generation.
    ///
    /// Works like [`FormatMacroGenerator::finalize`] with the addition of
    /// being provided a `printf_style` format string.
    fn finalize(
        self,
        format_string_fragments: &[PrintfFormatStringFragment],
    ) -> Result<TokenStream2>;

    /// Process a string fragment.
    ///
    /// **NOTE**: This string may contain unescaped `%` characters.
    /// However, most implementations of this trait can simply ignore string
    /// fragments as they will be included (with properly escaped `%`
    /// characters) as part of the format string passed to
    /// [`PrintfFormatMacroGenerator::finalize`].
    ///
    /// See [`FormatMacroGenerator::string_fragment`] for a disambiguation
    /// between a string fragment and string conversion.
    fn string_fragment(&mut self, string: &str) -> Result<()>;

    /// Process an integer conversion.
    ///
    /// May optionally return a printf format string (i.e. "%d") to override the
    /// default.
    fn integer_conversion(&mut self, ty: Ident, expression: Arg) -> Result<Option<String>>;

    /// Process a string conversion.
    ///
    /// May optionally return a printf format string (i.e. "%s") to override the
    /// default.
    ///
    /// See [`FormatMacroGenerator::string_fragment`] for a disambiguation
    /// between a string fragment and string conversion.
    fn string_conversion(&mut self, expression: Arg) -> Result<Option<String>>;

    /// Process a character conversion.
    ///
    /// May optionally return a printf format string (i.e. "%c") to override the
    /// default.
    fn char_conversion(&mut self, expression: Arg) -> Result<Option<String>>;

    /// Process a dynamically-typed conversion.
    ///
    /// # Errors
    ///
    /// Returns an [`Error`] if dynamically-typed conversions are not supported by
    /// this generator or if processing the argument fails.
    fn dynamic_conversion(&mut self, _expression: Arg) -> Result<()> {
        Err(Error::new("dynamic conversion not supported"))
    }
}

/// A fragment of a printf format string.
///
/// Printf format strings are built of multiple fragments.  These fragments can
/// be either a string ([`PrintfFormatStringFragment::String`]) or an expression
/// that evaluates to a `const &str` ([`PrintfFormatStringFragment::Expr`]).
/// These fragments can then be used to create a single `const &str` for use by
/// code generation.
///
/// # Example
/// ```
/// use pw_bytes::concat_static_strs;
/// use pw_format::macros::{PrintfFormatStringFragment, Result};
/// use quote::quote;
///
/// fn handle_fragments(format_string_fragments: &[PrintfFormatStringFragment]) -> Result<()> {
///   let format_string_pieces: Vec<_> = format_string_fragments
///     .iter()
///     .map(|fragment| fragment.as_token_stream("__pw_log_backend_crate"))
///     .collect::<Result<Vec<_>>>()?;
///
///   quote! {
///     let format_string = concat_static_strs!("prefix: ", #(#format_string_pieces),*, "\n");
///   };
///   Ok(())
/// }
/// ```
pub enum PrintfFormatStringFragment {
    /// A fragment that is a string.
    String(String),

    /// An expression that can be converted to a `const &str`.
    Expr {
        /// Argument to convert.
        arg: Arg,
        /// Trait used for getting the format specifier for the argument.
        ///
        /// One of `PrintfFormatter`, `PrintfHexFormatter`, `PrintfUpperHexFormatter`
        format_trait: Ident,
    },
}

impl PrintfFormatStringFragment {
    /// Returns a [`proc_macro2::TokenStream`] representing this fragment.
    pub fn as_token_stream(&self, printf_formatter_trait_location: &str) -> Result<TokenStream2> {
        let crate_name = format_ident!("{}", printf_formatter_trait_location);
        match self {
            Self::String(s) => Ok(quote! {#s}),
            #[cfg(not(feature = "nightly_tait"))]
            Self::Expr { arg, format_trait } => {
                let Arg::ExprCast(cast) = arg else {
                    return Err(Error::new(format!(
                        "Expected argument to dynamic format (%v/{{}}) to be a cast expression (e.g. x as i32), but found {}.",
                        arg.to_token_stream(),
                    )));
                };
                let ty = &cast.ty;
                Ok(quote! {
                  {
                    use #crate_name::#format_trait;
                    <#ty as #format_trait>::FORMAT_ARG
                  }
                })
            }
            #[cfg(feature = "nightly_tait")]
            Self::Expr { arg, format_trait } => Ok(quote! {
              {
                use #crate_name::#format_trait;
                type T = impl #format_trait;
                let _: &T = &(#arg);
                let arg = <T as #format_trait>::FORMAT_ARG;
                arg
              }
            }),
        }
    }
}

// Wraps a `PrintfFormatMacroGenerator` in a `FormatMacroGenerator` that
// generates the format string as it goes.
struct PrintfGenerator<GENERATOR: PrintfFormatMacroGenerator> {
    inner: GENERATOR,
    format_string_fragments: Vec<PrintfFormatStringFragment>,
}

impl<GENERATOR: PrintfFormatMacroGenerator> PrintfGenerator<GENERATOR> {
    // Append `format_string` to the current set of format string fragments.
    fn append_format_string(&mut self, format_string: &str) {
        // If the last fragment is a string, append to that.
        if let PrintfFormatStringFragment::String(s) = self
            .format_string_fragments
            .last_mut()
            .expect("format_string_fragments always has at least one entry")
        {
            s.push_str(format_string)
        } else {
            // If the last fragment is not a string, add a new string fragment.
            self.format_string_fragments
                .push(PrintfFormatStringFragment::String(
                    format_string.to_string(),
                ));
        }
    }
}

impl<GENERATOR: PrintfFormatMacroGenerator> FormatMacroGenerator for PrintfGenerator<GENERATOR> {
    fn finalize(self) -> Result<TokenStream2> {
        self.inner.finalize(&self.format_string_fragments)
    }

    fn string_fragment(&mut self, string: &str) -> Result<()> {
        // Escape '%' characters.
        let format_string = string.replace('%', "%%");

        self.append_format_string(&format_string);
        self.inner.string_fragment(string)
    }

    fn integer_conversion(
        &mut self,
        params: &FormatParams,
        signed: bool,
        type_width: u8, // in bits
        expression: Arg,
    ) -> Result<()> {
        let length_modifier = match type_width {
            8 => "hh",
            16 => "h",
            32 => "",
            64 => "ll",
            _ => {
                return Err(Error::new(format!(
                    "printf backend does not support {type_width} bit field width"
                )));
            }
        };

        let (conversion, ty) = match params.style {
            Style::None => {
                if signed {
                    ("d", format_ident!("i{type_width}"))
                } else {
                    ("u", format_ident!("u{type_width}"))
                }
            }
            Style::Octal => ("o", format_ident!("u{type_width}")),
            Style::Hex => ("x", format_ident!("u{type_width}")),
            Style::UpperHex => ("X", format_ident!("u{type_width}")),
            _ => {
                return Err(Error::new(format!(
                    "printf backend does not support formatting integers with {:?} style",
                    params.style
                )));
            }
        };

        let spec = match self.inner.integer_conversion(ty, expression)? {
            Some(spec) => spec,
            None => format!(
                "%{}{}{}",
                params.field_params(),
                length_modifier,
                conversion
            ),
        };
        self.append_format_string(&spec);

        Ok(())
    }

    fn string_conversion(&mut self, expression: Arg) -> Result<()> {
        let spec = self.inner.string_conversion(expression)?;
        self.append_format_string(spec.as_deref().unwrap_or("%s"));
        Ok(())
    }

    fn char_conversion(&mut self, expression: Arg) -> Result<()> {
        let spec = self.inner.char_conversion(expression)?;
        self.append_format_string(spec.as_deref().unwrap_or("%c"));
        Ok(())
    }

    fn dynamic_conversion(&mut self, expression: Arg, params: &FormatParams) -> Result<()> {
        self.inner.dynamic_conversion(expression.clone())?;

        self.append_format_string(&format!("%{}", params.field_params()));
        self.format_string_fragments
            .push(PrintfFormatStringFragment::Expr {
                arg: expression,
                format_trait: params.printf_format_trait()?,
            });
        Ok(())
    }
}

/// Generate code for a `pw_format` style proc macro that needs a `printf` format string.
///
/// `generate_printf` is a specialized version of [`generate`] which works with
/// [`PrintfFormatMacroGenerator`]
pub fn generate_printf(
    generator: impl PrintfFormatMacroGenerator,
    format_and_args: FormatAndArgs,
) -> core::result::Result<TokenStream2, syn::Error> {
    let generator = PrintfGenerator {
        inner: generator,
        format_string_fragments: vec![PrintfFormatStringFragment::String("".into())],
    };
    generate(generator, format_and_args)
}

/// A specialized generator for proc macros that produce [`core::fmt`] style format strings.
///
/// For proc macros that need to translate a `pw_format` invocation into a
/// [`core::fmt`] style format string, `CoreFmtFormatMacroGenerator` offers a
/// specialized form of [`FormatMacroGenerator`] that builds the format string
/// and provides it as an argument to
/// [`finalize`](CoreFmtFormatMacroGenerator::finalize).
///
/// In cases where a generator needs to override the conversion specifier (i.e.
/// `{}`), it can return it from its appropriate conversion method.
pub trait CoreFmtFormatMacroGenerator {
    /// Called by [`generate_core_fmt`] at the end of code generation.
    ///
    /// Works like [`FormatMacroGenerator::finalize`] with the addition of
    /// being provided a [`core::fmt`] format string.
    fn finalize(self, format_string: String) -> Result<TokenStream2>;

    /// Process a string fragment.
    ///
    /// **NOTE**: This string may contain unescaped `{` and `}` characters.
    /// However, most implementations of this trait can simply ignore string
    /// fragments as they will be included (with properly escaped `{` and `}`
    /// characters) as part of the format string passed to
    /// [`CoreFmtFormatMacroGenerator::finalize`].
    ///
    ///
    /// See [`FormatMacroGenerator::string_fragment`] for a disambiguation
    /// between a string fragment and string conversion.
    fn string_fragment(&mut self, string: &str) -> Result<()>;

    /// Process an integer conversion.
    fn integer_conversion(&mut self, ty: Ident, expression: Arg) -> Result<Option<String>>;

    /// Process a string conversion.
    fn string_conversion(&mut self, expression: Arg) -> Result<Option<String>>;

    /// Process a character conversion.
    fn char_conversion(&mut self, expression: Arg) -> Result<Option<String>>;

    /// Process a dynamically-typed conversion.
    ///
    /// # Errors
    ///
    /// Returns an [`Error`] if dynamically-typed conversions (`{}`) are not
    /// supported by this generator or if processing the argument fails.
    fn dynamic_conversion(&mut self, _expression: Arg) -> Result<()> {
        Err(Error::new("dynamic conversion ({}) not supported"))
    }
}

// Wraps a `CoreFmtFormatMacroGenerator` in a `FormatMacroGenerator` that
// generates the format string as it goes.
struct CoreFmtGenerator<GENERATOR: CoreFmtFormatMacroGenerator> {
    inner: GENERATOR,
    format_string: String,
}

impl<GENERATOR: CoreFmtFormatMacroGenerator> FormatMacroGenerator for CoreFmtGenerator<GENERATOR> {
    fn finalize(self) -> Result<TokenStream2> {
        self.inner.finalize(self.format_string)
    }

    fn string_fragment(&mut self, string: &str) -> Result<()> {
        // Escape '{' and '}' characters.
        let format_string = string.replace('{', "{{").replace('}', "}}");

        self.format_string.push_str(&format_string);
        self.inner.string_fragment(string)
    }

    fn integer_conversion(
        &mut self,
        params: &FormatParams,
        signed: bool,
        type_width: u8, // in bits
        expression: Arg,
    ) -> Result<()> {
        let ty = if signed {
            format_ident!("i{type_width}")
        } else {
            format_ident!("u{type_width}")
        };

        let spec = match self.inner.integer_conversion(ty, expression)? {
            Some(spec) => spec,
            None => params.core_fmt_specifier()?,
        };
        self.format_string.push_str(&spec);

        Ok(())
    }

    fn string_conversion(&mut self, expression: Arg) -> Result<()> {
        let spec = self.inner.string_conversion(expression)?;
        self.format_string.push_str(spec.as_deref().unwrap_or("{}"));
        Ok(())
    }

    fn char_conversion(&mut self, expression: Arg) -> Result<()> {
        let spec = self.inner.char_conversion(expression)?;
        self.format_string.push_str(spec.as_deref().unwrap_or("{}"));
        Ok(())
    }

    fn dynamic_conversion(&mut self, expression: Arg, params: &FormatParams) -> Result<()> {
        self.inner.dynamic_conversion(expression)?;
        self.format_string.push_str(&params.core_fmt_specifier()?);
        Ok(())
    }
}

/// Generate code for a `pw_format` style proc macro that needs a [`core::fmt`] format string.
///
/// `generate_core_fmt` is a specialized version of [`generate`] which works with
/// [`CoreFmtFormatMacroGenerator`]
pub fn generate_core_fmt(
    generator: impl CoreFmtFormatMacroGenerator,
    format_and_args: FormatAndArgs,
) -> core::result::Result<TokenStream2, syn::Error> {
    let generator = CoreFmtGenerator {
        inner: generator,
        format_string: "".into(),
    };
    generate(generator, format_and_args)
}

#[cfg(test)]
mod tests {
    use super::*;

    struct NoOpGenerator;

    impl FormatMacroGenerator for NoOpGenerator {
        fn finalize(self) -> Result<TokenStream2> {
            Ok(TokenStream2::new())
        }

        fn string_fragment(&mut self, _string: &str) -> Result<()> {
            Ok(())
        }

        fn integer_conversion(
            &mut self,
            _params: &FormatParams,
            _signed: bool,
            _type_width: u8,
            _expression: Arg,
        ) -> Result<()> {
            Ok(())
        }

        fn string_conversion(&mut self, _expression: Arg) -> Result<()> {
            Ok(())
        }

        fn char_conversion(&mut self, _expression: Arg) -> Result<()> {
            Ok(())
        }

        fn dynamic_conversion(&mut self, _expression: Arg, _params: &FormatParams) -> Result<()> {
            Ok(())
        }
    }

    #[test]
    fn rejects_variable_width_character_format() {
        let parsed: FormatAndArgsFlavor<PrintfFormatStringParser> =
            syn::parse_str("\"%*c\", 4, 'a'").unwrap();
        let err = generate(NoOpGenerator, parsed.into()).unwrap_err();
        assert_eq!(
            err.to_string(),
            "Variable width '*' character formats are not supported."
        );
    }

    #[test]
    fn rejects_variable_precision_character_format() {
        let parsed: FormatAndArgsFlavor<PrintfFormatStringParser> =
            syn::parse_str("\"%.*c\", 4, 'a'").unwrap();
        let err = generate(NoOpGenerator, parsed.into()).unwrap_err();
        assert_eq!(
            err.to_string(),
            "Variable precision '*' character formats are not supported."
        );
    }

    #[test]
    fn rejects_variable_precision_dynamic_format() {
        let parsed: FormatAndArgsFlavor<PrintfFormatStringParser> =
            syn::parse_str("\"%.*v\", 4, 1").unwrap();
        let err = generate(NoOpGenerator, parsed.into()).unwrap_err();
        assert_eq!(
            err.to_string(),
            "Variable precision '*' dynamic formats are not supported."
        );
    }

    #[derive(Default)]
    struct RecordingGenerator {
        fragments: Vec<String>,
        int_specs: Vec<(bool, u8)>,
    }

    impl FormatMacroGenerator for RecordingGenerator {
        fn finalize(self) -> Result<TokenStream2> {
            let joined = self.fragments.join("|");
            Ok(quote!(#joined))
        }

        fn string_fragment(&mut self, string: &str) -> Result<()> {
            self.fragments.push(string.to_string());
            Ok(())
        }

        fn integer_conversion(
            &mut self,
            _params: &FormatParams,
            signed: bool,
            type_width: u8,
            _expression: Arg,
        ) -> Result<()> {
            self.fragments.push(format!("<INT:{signed}:{type_width}>"));
            self.int_specs.push((signed, type_width));
            Ok(())
        }

        fn string_conversion(&mut self, _expression: Arg) -> Result<()> {
            Ok(())
        }

        fn char_conversion(&mut self, _expression: Arg) -> Result<()> {
            Ok(())
        }

        fn dynamic_conversion(&mut self, _expression: Arg, _params: &FormatParams) -> Result<()> {
            Ok(())
        }
    }

    fn run_generate(input: &str) -> core::result::Result<String, syn::Error> {
        let parsed: FormatAndArgsFlavor<PrintfFormatStringParser> = syn::parse_str(input)?;
        generate(RecordingGenerator::default(), parsed.into()).map(|ts| ts.to_string())
    }

    #[test]
    fn generates_bit_field_literal_domains_variable_outer() {
        let out = run_generate("\"Err: ${::pw::Status/5,msg}#%08x\", tok as u32").unwrap();
        assert_eq!(out, "\"Err: |${::pw::Status/5,msg}#|<INT:false:32>\"");

        let out_dec = run_generate("\"${low/5,high}10#%010d\", tok as i32").unwrap();
        assert_eq!(out_dec, "\"${low/5,high}10#|<INT:true:32>\"");

        let out_udec = run_generate("\"${low/5,high}10#%010u\", tok as u32").unwrap();
        assert_eq!(out_udec, "\"${low/5,high}10#|<INT:false:32>\"");
    }

    #[test]
    fn generates_bit_field_non_variable_low_with_variable_high() {
        for (input, expected) in [
            (
                "\"${/5,${high}#%08x}#%08x\", high_tok as u32, outer as u32",
                "\"${/5,|${high}#|<INT:false:32>|}#|<INT:false:32>\"",
            ),
            (
                "\"${low/5,${high}#%08x}#%08x\", high_tok as u32, outer as u32",
                "\"${low/5,|${high}#|<INT:false:32>|}#|<INT:false:32>\"",
            ),
            (
                "\"${${enum_domain}#aaafaa85/5,${high}10#%010d}#fe8fd645\", high_tok as i32",
                "\"${${enum_domain}#aaafaa85/5,|${high}10#|<INT:true:32>|}#fe8fd645\"",
            ),
        ] {
            assert_eq!(run_generate(input).unwrap(), expected, "input: {input}");
        }
    }

    #[test]
    fn generates_bit_field_variable_low_variants() {
        let out_var_lit =
            run_generate("\"${${enum_dom}#%08x/5,high}#fe8fd645\", low_tok as u32").unwrap();
        assert_eq!(
            out_var_lit,
            "\"${${enum_dom}#|<INT:false:32>|/5,high}#fe8fd645\""
        );

        let out_var_var_lit = run_generate(
            "\"${${enum_dom}#%08x/5,${other}10#%010d}#fe8fd645\", low_tok as u32, high_tok as i32",
        )
        .unwrap();
        assert_eq!(
            out_var_var_lit,
            "\"${${enum_dom}#|<INT:false:32>|/5,|${other}10#|<INT:true:32>|}#fe8fd645\""
        );

        let out_all_var = run_generate(
            "\"${${enum_dom}#%08x/5,${other}10#%010d}#%08x\", low_tok as u32, high_tok as i32, outer as u32",
        )
        .unwrap();
        assert_eq!(
            out_all_var,
            "\"${${enum_dom}#|<INT:false:32>|/5,|${other}10#|<INT:true:32>|}#|<INT:false:32>\""
        );
    }

    #[test]
    fn generates_bit_field_purely_literal_consumes_no_args() {
        let out = run_generate("\"${low/5,high}#fe8fd645\"").unwrap();
        assert_eq!(out, "\"${low/5,high}#fe8fd645\"");
    }

    #[test]
    fn generates_bit_field_custom_prefix_and_missing_arg_errors() {
        let fs = FormatString::parse_printf_with_prefix("@{low/5,@{high}#%08x}#%08x", '@').unwrap();
        let FormatFragment::NestedToken(spec) = &fs.fragments[0] else {
            panic!("expected NestedToken");
        };
        let mut gen = RecordingGenerator::default();
        let mut args = VecDeque::from([
            Arg::ExprCast(syn::parse_str("a as u32").unwrap()),
            Arg::ExprCast(syn::parse_str("b as u32").unwrap()),
        ]);
        handle_nested_token(&mut gen, spec, &mut args).unwrap();
        assert_eq!(
            gen.fragments,
            vec![
                "@{low/5,",
                "@{high}#",
                "<INT:false:32>",
                "}#",
                "<INT:false:32>"
            ]
        );
        assert!(args.is_empty());

        let err = run_generate("\"${${enum_dom}#%08x/5,${other}#%08x}#%08x\", low_tok as u32")
            .unwrap_err();
        assert!(err.to_string().contains("No argument given"), "err: {err}");
    }
}
