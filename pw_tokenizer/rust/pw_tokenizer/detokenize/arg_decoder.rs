// Copyright 2026 The Pigweed Authors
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

//! Recursive format string and nested token decoding engine for `pw_tokenizer`.

use std::borrow::Cow;

pub use pw_format::{canonicalize_domain, canonicalize_domain_cow, MAX_FIELD_LEN};
use pw_format::{Arg, FormatFragment, FormatString, NestedDomain, SimpleNestedDomain};

pub use super::decoded::{DecodeMetrics, DecodedFormatString};
pub use super::error::{
    format_error_placeholder, RawSpecErrorFormatter, TokenizerError, TokenizerErrorFormatter,
};
use super::primitives::{
    decode_char, decode_float, decode_pointer, decode_signed_int, decode_string,
    decode_unsigned_int,
};
use super::varint::{decode_unsigned_varint, decode_varint, ArgStatus};

/// Maximum nested recursion depth for nested format strings (variable tokens).
pub const MAX_RECURSION_DEPTH: usize = 16;

/// Default number of passes for recursive literal token text expansion.
pub const DEFAULT_RECURSION_PASSES: usize = 4;

/// Trait for resolving format strings for tokens in a domain.
pub trait TokenResolver {
    /// Resolves the format string for a token in a domain.
    fn resolve_format_string(&self, token: u32, domain: &str) -> Option<&str>;

    /// Resolves a pre-parsed format string for a token in a domain, if available.
    fn resolve_parsed_format_string(&self, _token: u32, _domain: &str) -> Option<&FormatString> {
        None
    }
}

pub(super) enum ResolvedNestedDomain {
    Single(String),
    BitField {
        low: String,
        low_bits: u8,
        high: String,
    },
}

pub(super) const fn bit_field_masks(low_bits: u8) -> Option<(u32, u32)> {
    let low_mask = match low_bits {
        0 => 0,
        1..=31 => (1u32 << low_bits) - 1,
        32 => u32::MAX,
        _ => return None,
    };
    Some((low_mask, !low_mask))
}

/// An empty token resolver that resolves nothing.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct EmptyResolver;

impl TokenResolver for EmptyResolver {
    fn resolve_format_string(&self, _token: u32, _domain: &str) -> Option<&str> {
        None
    }
}

mod session;

use session::DecodingSession;

/// Binary argument decoder for tokenized format strings.
///
/// # Lifetimes
///
/// * `'a` - The lifetime of the [`TokenResolver`] used to look up nested token
///   format strings and domains.
#[derive(Clone, Copy)]
pub struct Decoder<'a> {
    /// Resolver used to look up nested token IDs and domain format strings.
    resolver: &'a dyn TokenResolver,
}

impl core::fmt::Debug for Decoder<'_> {
    fn fmt(&self, f: &mut core::fmt::Formatter<'_>) -> core::fmt::Result {
        f.debug_struct("Decoder").finish_non_exhaustive()
    }
}

/// Recursion state and domain configuration carried across nested token expansions.
///
/// # Lifetimes
///
/// * `'b` - The lifetime of the default domain name slice active for the current
///   format string evaluation.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct RecursionContext<'b> {
    /// Default domain name used when a nested token omits an explicit domain.
    default_domain: &'b str,
    /// Current variable-token recursion depth (`0` at the root format string).
    depth: usize,
    /// Maximum allowed variable-token recursion depth before failing with a decode error.
    max_depth: usize,
    /// Maximum number of iterative literal-token text expansion passes.
    max_literal_passes: usize,
}

impl<'b> RecursionContext<'b> {
    const fn child<'c>(&'c self, domain: &'c str) -> RecursionContext<'c> {
        RecursionContext {
            default_domain: domain,
            depth: self.depth + 1,
            max_depth: self.max_depth,
            max_literal_passes: self.max_literal_passes,
        }
    }
}

impl<'a> Decoder<'a> {
    /// Creates a new decoder with the given token resolver.
    #[must_use]
    pub const fn new(resolver: &'a dyn TokenResolver) -> Self {
        Self { resolver }
    }

    /// Decodes binary arguments against the format string.
    #[must_use]
    pub fn decode<'b>(
        &self,
        format_string: &'b FormatString,
        payload: &[u8],
        date_removed: &'b str,
    ) -> DecodedFormatString<'b> {
        self.decode_with_domain_and_depth(
            format_string,
            payload,
            date_removed,
            "",
            MAX_RECURSION_DEPTH,
        )
    }

    /// Decodes binary arguments against the format string with a default domain.
    #[must_use]
    pub fn decode_with_domain<'b>(
        &self,
        format_string: &'b FormatString,
        payload: &[u8],
        date_removed: &'b str,
        default_domain: &str,
    ) -> DecodedFormatString<'b> {
        self.decode_with_domain_and_depth(
            format_string,
            payload,
            date_removed,
            default_domain,
            MAX_RECURSION_DEPTH,
        )
    }

    /// Decodes binary arguments against the format string with domain and max recursion depth.
    #[must_use]
    pub fn decode_with_domain_and_depth<'b>(
        &self,
        format_string: &'b FormatString,
        payload: &[u8],
        date_removed: &'b str,
        default_domain: &str,
        max_depth: usize,
    ) -> DecodedFormatString<'b> {
        self.decode_with_domain_depth_and_literal_passes(
            format_string,
            payload,
            date_removed,
            default_domain,
            max_depth,
            1,
        )
    }

    /// Decodes binary arguments against the format string with domain and max literal token recursion passes.
    #[must_use]
    pub fn decode_with_domain_and_recursion<'b>(
        &self,
        format_string: Cow<'b, FormatString>,
        payload: &[u8],
        date_removed: &'b str,
        default_domain: &str,
        max_literal_passes: usize,
    ) -> DecodedFormatString<'b> {
        let rec_ctx = RecursionContext {
            default_domain,
            depth: 0,
            max_depth: MAX_RECURSION_DEPTH,
            max_literal_passes,
        };
        self.decode_with_depth(format_string, payload, date_removed, rec_ctx)
    }

    /// Decodes binary arguments against the format string with domain, max format depth, and max literal token passes.
    #[must_use]
    pub fn decode_with_domain_depth_and_literal_passes<'b>(
        &self,
        format_string: &'b FormatString,
        payload: &[u8],
        date_removed: &'b str,
        default_domain: &str,
        max_depth: usize,
        max_literal_passes: usize,
    ) -> DecodedFormatString<'b> {
        let rec_ctx = RecursionContext {
            default_domain,
            depth: 0,
            max_depth,
            max_literal_passes,
        };
        self.decode_with_depth(Cow::Borrowed(format_string), payload, date_removed, rec_ctx)
    }

    /// Expands literal nested tokens in plain text up to `max_passes` times,
    /// treating `%` characters as literal text rather than conversion specifiers.
    #[must_use]
    pub fn expand_literal_tokens(
        &self,
        text: &str,
        default_domain: &str,
        prefix: char,
        max_passes: usize,
    ) -> String {
        if !text.contains(prefix) {
            return text.to_string();
        }
        let mut current = text.to_string();
        for _ in 0..max_passes {
            if !current.contains(prefix) {
                break;
            }
            let fmt_str = FormatString::parse_nested_tokens_with_prefix(&current, prefix);
            if !fmt_str
                .fragments
                .iter()
                .any(|f| matches!(f, FormatFragment::NestedToken(_)))
            {
                break;
            }
            let pass_ctx = RecursionContext {
                default_domain,
                depth: 0,
                max_depth: MAX_RECURSION_DEPTH,
                max_literal_passes: 1,
            };
            let next = self
                .decode_with_depth(Cow::Owned(fmt_str), &[], "", pass_ctx)
                .value();
            if next == current {
                break;
            }
            current = next;
        }
        current
    }

    fn decode_with_depth<'b>(
        &self,
        format_string: Cow<'b, FormatString>,
        payload: &[u8],
        date_removed: &'b str,
        rec_ctx: RecursionContext<'_>,
    ) -> DecodedFormatString<'b> {
        let mut cursor = payload;
        let mut decoded_args = Vec::with_capacity(format_string.fragments.len());
        let mut metrics = DecodeMetrics::default();

        self.decode_ctx(
            &format_string,
            &mut cursor,
            &mut decoded_args,
            &mut metrics,
            rec_ctx,
        );

        metrics.finalize(payload.len(), cursor.len());

        DecodedFormatString {
            fmt_str: format_string,
            decoded_args,
            metrics,
            date_removed: Cow::Borrowed(date_removed),
        }
    }

    fn resolve_domain_from_canonical_token(
        &self,
        token: u32,
        canonical_domain: &str,
    ) -> Result<String, TokenizerError> {
        let Some(resolved) = self.resolver.resolve_format_string(token, canonical_domain) else {
            return Err(TokenizerError::DecodeError);
        };
        Ok(canonicalize_domain(resolved))
    }

    fn resolve_domain_from_token(
        &self,
        token: u32,
        domain_str: &str,
        default_domain: &str,
    ) -> Result<String, TokenizerError> {
        let canonical = effective_domain(domain_str, default_domain);
        self.resolve_domain_from_canonical_token(token, &canonical)
    }

    fn resolve_simple_domain(
        &self,
        domain: &SimpleNestedDomain,
        cursor: &mut &[u8],
        default_domain: &str,
    ) -> Result<String, TokenizerError> {
        match domain {
            SimpleNestedDomain::Default => Ok(canonicalize_domain(default_domain)),
            SimpleNestedDomain::Literal(name) => Ok(canonicalize_domain(name)),
            SimpleNestedDomain::LiteralToken { domain, token } => {
                self.resolve_domain_from_token(*token, domain, default_domain)
            }
            SimpleNestedDomain::VariableToken { domain } => {
                let canonical = effective_domain(domain, default_domain);
                let token = self.decode_token_arg(cursor, &canonical)?;
                self.resolve_domain_from_canonical_token(token, &canonical)
            }
        }
    }

    fn resolve_nested_domain(
        &self,
        domain: &NestedDomain,
        cursor: &mut &[u8],
        default_domain: &str,
    ) -> Result<ResolvedNestedDomain, TokenizerError> {
        match domain {
            NestedDomain::Default => Ok(ResolvedNestedDomain::Single(canonicalize_domain(
                default_domain,
            ))),
            NestedDomain::Literal(name) => {
                Ok(ResolvedNestedDomain::Single(canonicalize_domain(name)))
            }
            NestedDomain::LiteralToken { domain, token } => self
                .resolve_domain_from_token(*token, domain, default_domain)
                .map(ResolvedNestedDomain::Single),
            NestedDomain::VariableToken { domain } => {
                let canonical = effective_domain(domain, default_domain);
                let token = self.decode_token_arg(cursor, &canonical)?;
                self.resolve_domain_from_canonical_token(token, &canonical)
                    .map(ResolvedNestedDomain::Single)
            }
            NestedDomain::BitField {
                low,
                low_bits,
                high,
            } => {
                let low_resolved = self.resolve_simple_domain(low, cursor, default_domain)?;
                let high_resolved = self.resolve_simple_domain(high, cursor, default_domain)?;
                Ok(ResolvedNestedDomain::BitField {
                    low: low_resolved,
                    low_bits: *low_bits,
                    high: high_resolved,
                })
            }
        }
    }

    fn decode_token_arg(&self, cursor: &mut &[u8], domain: &str) -> Result<u32, TokenizerError> {
        self.decode_token_arg_with(cursor, |token| {
            self.resolver.resolve_format_string(token, domain).is_some()
        })
    }

    fn decode_bit_field_token_arg(
        &self,
        cursor: &mut &[u8],
        low_domain: &str,
        low_bits: u8,
        high_domain: &str,
    ) -> Result<u32, TokenizerError> {
        let Some((low_mask, high_mask)) = bit_field_masks(low_bits) else {
            return Err(TokenizerError::DecodeError);
        };
        self.decode_token_arg_with(cursor, |token| {
            let low_matches = low_mask != 0
                && self
                    .resolver
                    .resolve_format_string(token & low_mask, low_domain)
                    .is_some();
            let high_matches = high_mask != 0
                && self
                    .resolver
                    .resolve_format_string(token & high_mask, high_domain)
                    .is_some();
            low_matches || high_matches
        })
    }

    fn decode_token_arg_with<F>(
        &self,
        cursor: &mut &[u8],
        matches_token: F,
    ) -> Result<u32, TokenizerError>
    where
        F: Fn(u32) -> bool,
    {
        if cursor.is_empty() {
            return Err(TokenizerError::Missing);
        }

        // Tokenized arguments for `%08x` / `$#%08x` can be encoded in two ways:
        // - Zigzag-encoded varints (Pigweed's standard tokenized arg format for `%08x` / `%d`).
        // - Unsigned LEB128 varints (e.g. from `%u` or raw token values).
        //
        // A byte sequence such as `[0x02]` decodes to either zigzag 1 or unsigned 2.
        // To resolve this ambiguity deterministically, zigzag interpretation is
        // prioritized first: if the zigzag-decoded token exists in the database
        // for this domain, it is selected. If the zigzag lookup misses, unsigned
        // varint decoding and lookup is attempted as a fallback. If neither matches,
        // the zigzag token is preserved so error placeholders match standard `%08x`
        // tokenized argument expectations.
        let mut peek_cursor = *cursor;
        let (status, zigzag_val) = decode_varint(&mut peek_cursor);
        if status != ArgStatus::Ok {
            *cursor = peek_cursor;
            let err = match status {
                ArgStatus::Missing => TokenizerError::Missing,
                _ => TokenizerError::DecodeError,
            };
            return Err(err);
        }

        // Extract the lower 32 bits of the zigzag-decoded 64-bit integer.
        // 32-bit tokens with bit 31 set are sign-extended into `i32`/`i64` when
        // zigzag-encoded by C/C++/Rust tokenizers, so their lower 4 little-endian
        // bytes recover the original 32-bit token ID without truncation warnings.
        let [b0, b1, b2, b3, ..] = zigzag_val.to_le_bytes();
        let zigzag_token = u32::from_le_bytes([b0, b1, b2, b3]);
        if matches_token(zigzag_token) {
            *cursor = peek_cursor;
            return Ok(zigzag_token);
        }

        // Fall back to checking raw unsigned varint if zigzag lookup missed.
        let mut raw_cursor = *cursor;
        let raw_token = match decode_unsigned_varint(&mut raw_cursor) {
            (ArgStatus::Ok, raw_val) => u32::try_from(raw_val).ok(),
            _ => None,
        };
        if let Some(token) = raw_token.filter(|&token| matches_token(token)) {
            *cursor = raw_cursor;
            return Ok(token);
        }

        *cursor = peek_cursor;
        Ok(zigzag_token)
    }

    fn decode_ctx(
        &self,
        format_string: &FormatString,
        cursor: &mut &[u8],
        decoded_args: &mut Vec<Result<Arg, TokenizerError>>,
        metrics: &mut DecodeMetrics,
        rec_ctx: RecursionContext<'_>,
    ) {
        // The root format string begins at depth 0. Levels 0..=max_depth are valid
        // execution contexts. If recursion exceeds max_depth, abort this level.
        if rec_ctx.depth > rec_ctx.max_depth {
            metrics.decoding_errors += 1;
            decoded_args.push(Err(TokenizerError::DecodeError));
            return;
        }

        let mut session = DecodingSession {
            decoder: self,
            cursor,
            decoded_args,
            metrics,
            rec_ctx,
            has_error: false,
        };

        for fragment in &format_string.fragments {
            match fragment {
                FormatFragment::Literal(_) => continue,
                FormatFragment::NestedToken(token_spec) => {
                    session.decode_nested_token(token_spec);
                }
                FormatFragment::Conversion(spec) => {
                    session.decode_conversion(spec);
                }
            }
        }
    }
}

fn effective_domain(domain: &str, default_domain: &str) -> String {
    let target = if domain.is_empty() {
        default_domain
    } else {
        domain
    };
    canonicalize_domain(target)
}

#[cfg(test)]
mod tests {
    use std::collections::HashMap;

    use pw_varint::VarintEncode;

    use super::*;

    const TYPE_DOMAIN: &str = "type";

    struct MockTokenResolver {
        format_strings: HashMap<(u32, String), String>,
    }

    impl MockTokenResolver {
        fn new() -> Self {
            Self {
                format_strings: HashMap::new(),
            }
        }

        fn register(&mut self, token: u32, domain: &str, format_string: &str) {
            self.format_strings
                .insert((token, domain.to_string()), format_string.to_string());
        }
    }

    impl TokenResolver for MockTokenResolver {
        fn resolve_format_string(&self, token: u32, domain: &str) -> Option<&str> {
            self.format_strings
                .get(&(token, domain.to_string()))
                .map(|s| s.as_str())
        }
    }

    #[test]
    fn test_decoder_ambiguous_token_resolution() {
        let mut resolver = MockTokenResolver::new();
        // Token 100 (zigzag for 200) and Token 200 (unsigned varint for 200)
        resolver.register(100, "", "zigzag_match");
        resolver.register(200, "", "unsigned_match");
        // For fallback test: only token 202 is registered (token 101 is not registered)
        resolver.register(202, "", "unsigned_fallback");

        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Out: $#%08x").unwrap();

        // 200 encoded as varint: [0xc8, 0x01].
        // Both tokens exist: zigzag takes precedence.
        let ambiguous_payload = [0xc8, 0x01];
        let res = decoder.decode(&fmt, &ambiguous_payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Out: zigzag_match");

        // When zigzag token (101 -> raw 202: [0xca, 0x01]) is NOT registered,
        // but unsigned token 202 is registered, fallback to unsigned succeeds.
        let fallback_payload = [0xca, 0x01];
        let res = decoder.decode(&fmt, &fallback_payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Out: unsigned_fallback");
    }

    #[test]
    fn test_decoder_truncated_varint_eof() {
        let resolver = EmptyResolver;
        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Num: %d, Str: %s").unwrap();

        // 0x80 has continuation bit set, but slice ends immediately (EOF mid-varint).
        let payload = [0x80];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(!res.is_successful());
        assert_eq!(res.value(), "Num: %d, Str: %s");
        assert_eq!(
            res.value_with_errors(),
            "Num: <[%d ERROR]>, Str: <[%s SKIPPED]>"
        );
    }

    #[test]
    fn test_decoder_truncated_string_eof() {
        let resolver = EmptyResolver;
        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Str: %s, Num: %d").unwrap();

        // Header 0x05 declares 5 bytes, but only 2 bytes follow before EOF.
        let payload = [0x05, b'h', b'i'];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(!res.is_successful());
        assert_eq!(res.value(), "Str: %s, Num: %d");
        assert_eq!(
            res.value_with_errors(),
            "Str: <[%s ERROR (hi)]>, Num: <[%d SKIPPED]>"
        );
    }

    #[test]
    fn test_decoder_truncated_string_mid_utf8_preserves_valid_prefix() {
        let resolver = EmptyResolver;
        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Str: %s, Num: %d").unwrap();

        // Header 0x06 declares 6 bytes, but only 4 bytes follow ("hi " + incomplete '€' start byte 0xE2).
        let payload = [0x06, b'h', b'i', b' ', 0xe2];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(!res.is_successful());
        assert_eq!(res.value(), "Str: %s, Num: %d");
        assert_eq!(
            res.value_with_errors(),
            "Str: <[%s ERROR (hi )]>, Num: <[%d SKIPPED]>"
        );
    }

    #[test]
    fn test_decoder_nested_type_primitives() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(1, TYPE_DOMAIN, "%lld");
        resolver.register(2, TYPE_DOMAIN, "%s");

        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Value: ${type}#%08x").unwrap();

        // Signed int: type token 1 (zigzag 2 = 0x02), int -5 (zigzag 9 = 0x09)
        let payload = [0x02, 0x09];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Value: -5");

        // String: type token 2 (zigzag 4 = 0x04), string "hello" (len 5 = 0x05)
        let payload = [0x04, 0x05, b'h', b'e', b'l', b'l', b'o'];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Value: hello");
    }

    #[test]
    fn test_decoder_nested_type_recursive_struct() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(1, TYPE_DOMAIN, "%d");
        resolver.register(10, TYPE_DOMAIN, "Point { x: %d, y: %d }");
        resolver.register(20, TYPE_DOMAIN, "Some(${type}#%08x)");
        resolver.register(21, TYPE_DOMAIN, "None");

        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Data: ${type}#%08x").unwrap();

        // Point { x: 10 (zigzag 20=0x14), y: 20 (zigzag 40=0x28) }
        let payload = [0x14, 0x14, 0x28];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Data: Point { x: 10, y: 20 }");

        // Some(100): token 20 (zigzag 40=0x28), then token 1 (zigzag 2=0x02), then 100 (zigzag 200 = 0xc8, 0x01)
        let payload = [0x28, 0x02, 0xc8, 0x01];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Data: Some(100)");

        // None: token 21 (zigzag 42=0x2a)
        let payload = [0x2a];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Data: None");
    }

    #[test]
    fn test_decoder_nested_type_unknown_token() {
        let resolver = MockTokenResolver::new();
        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Value: ${type}#%08x").unwrap();

        // Type token 99 is not registered
        let payload = [0x63, 0x01, 0x02];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(!res.is_successful());
        assert_eq!(res.value_with_errors(), "Value: <[${type}#%08x ERROR]>");
        assert_eq!(res.value(), "Value: ${type}#%08x");
    }

    #[test]
    fn test_decoder_nested_type_recursion_limit() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(1, TYPE_DOMAIN, "%d");
        resolver.register(20, TYPE_DOMAIN, "Some(${type}#%08x)");
        resolver.register(99, TYPE_DOMAIN, "${type}#%08x");

        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Data: ${type}#%08x").unwrap();

        // 16 levels: 15 'Some(${type}#%08x)' (token 20 = zigzag 40 = 0x28) followed by 1 '%d' (token 1 = zigzag 2 = 0x02) with int 42 (zigzag 84 = 0x54).
        // Depth 0: Data: ${type}#%08x
        // Depth 1..=15: Some(${type}#%08x)
        // Depth 16: %d (val 42)
        // Total depth reached is 16, which is <= MAX_RECURSION_DEPTH (16).
        let mut valid_payload = vec![0x28; 15];
        valid_payload.push(0x02);
        valid_payload.push(0x54);
        let res = decoder.decode(&fmt, &valid_payload, "");
        assert!(res.is_successful());
        let expected = format!("Data: {}42{}", "Some(".repeat(15), ")".repeat(15));
        assert_eq!(res.value(), expected);

        // 17 levels: 16 'Some(${type}#%08x)' followed by '%d' with int 42.
        // At depth 16, nested token encounters depth >= MAX_RECURSION_DEPTH and fails.
        let mut exceeded_payload = vec![0x28; 16];
        exceeded_payload.push(0x02);
        exceeded_payload.push(0x54);
        let res = decoder.decode(&fmt, &exceeded_payload, "");
        assert!(!res.is_successful());
        let expected_raw = format!(
            "Data: {}${{type}}#%08x{}",
            "Some(".repeat(16),
            ")".repeat(16)
        );
        let expected_err = format!(
            "Data: {}<[${{type}}#%08x ERROR]>{}",
            "Some(".repeat(16),
            ")".repeat(16)
        );
        assert_eq!(res.value(), expected_raw);
        assert_eq!(res.value_with_errors(), expected_err);

        // Infinite self-recursion: token 99 is "${type}#%08x" (zigzag 198 = [0xc6, 0x01]), payload has 30 copies of token 99.
        let cyclic_payload = [0xc6, 0x01].repeat(30);
        let res = decoder.decode(&fmt, &cyclic_payload, "");
        assert!(!res.is_successful());
        assert_eq!(res.value(), "Data: ${type}#%08x");
        assert_eq!(res.value_with_errors(), "Data: <[${type}#%08x ERROR]>");
    }

    #[test]
    fn test_decoder_error_skipping() {
        let resolver = MockTokenResolver::new();
        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("A: %d, B: %s, C: %d").unwrap();

        // %d has corrupted 10-byte varint, so %s and second %d should be skipped
        let payload = vec![0x80; 10];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(!res.is_successful());
        assert_eq!(
            res.value_with_errors(),
            "A: <[%d ERROR]>, B: <[%s SKIPPED]>, C: <[%d SKIPPED]>"
        );
        assert_eq!(res.value(), "A: %d, B: %s, C: %d");
    }

    #[test]
    fn test_decoder_star_width_and_precision() {
        let resolver = EmptyResolver;
        let decoder = Decoder::new(&resolver);

        // %*d: width 5 (zigzag 10 = 0x0a), val 42 (zigzag 84 = 0x54)
        let fmt = FormatString::parse_printf("Num: %*d").unwrap();
        let payload = [0x0a, 0x54];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Num:    42");

        // %*d with negative width: width -5 (zigzag 9 = 0x09), val 42
        let payload = [0x09, 0x54];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Num: 42   ");

        // %.*s: precision 3 (zigzag 6 = 0x06), string "hello" (len 5 = 0x05)
        let fmt = FormatString::parse_printf("Str: %.*s").unwrap();
        let payload = [0x06, 0x05, b'h', b'e', b'l', b'l', b'o'];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Str: hel");
    }

    #[test]
    fn test_decoder_nested_token_default_domain() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(0x1234, "", "hello %d");

        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Token: $#%08x").unwrap();

        // 0x1234 as unsigned varint: [0xb4, 0x24]
        // int arg 42: zigzag 84 = 0x54
        let payload = [0xb4, 0x24, 0x54];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Token: hello 42");
    }

    #[test]
    fn test_decoder_nested_token_explicit_domain() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(0x5678, "custom_domain", "Status: %s");

        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Msg: ${custom_domain}#%08x").unwrap();

        // Token 0x5678 unsigned varint: [0xf8, 0xac, 0x01]
        // string "OK": len 2 = 0x02, 'O', 'K'
        let payload = [0xf8, 0xac, 0x01, 0x02, b'O', b'K'];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Msg: Status: OK");
    }

    #[test]
    fn test_decoder_doubly_nested_token() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(0x100, "", "my_domain");
        resolver.register(0x200, "my_domain", "NestedVal %d");

        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Double: ${$#%08x}#%08x").unwrap();

        // Domain token 0x100: [0x80, 0x02]
        // Value token 0x200: [0x80, 0x04]
        // arg 99: zigzag 198 = [0xc6, 0x01]
        let payload = [0x80, 0x02, 0x80, 0x04, 0xc6, 0x01];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Double: NestedVal 99");
    }

    #[test]
    fn test_decoder_doubly_nested_token_with_domain() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(0x100, "root_domain", "leaf_domain");
        resolver.register(0x200, "leaf_domain", "LeafResult");

        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Double: ${${root_domain}#%08x}#%08x").unwrap();

        // Domain token 0x100: [0x80, 0x02]
        // Value token 0x200: [0x80, 0x04]
        let payload = [0x80, 0x02, 0x80, 0x04];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Double: LeafResult");
    }

    #[test]
    fn test_decoder_nested_token_custom_prefix() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(0x300, "", "Custom: %s");

        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf_with_prefix("Value: ~#%08x", '~').unwrap();

        // Token 0x300: [0x80, 0x06]
        // string "works": len 5 = 0x05, "works"
        let payload = [0x80, 0x06, 0x05, b'w', b'o', b'r', b'k', b's'];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Value: Custom: works");
    }

    #[test]
    fn test_decoder_nested_token_type_domain() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(0x400, TYPE_DOMAIN, "Point { x: %d, y: %d }");

        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("Struct: ${type}#%08x").unwrap();

        // Token 0x400: [0x80, 0x08]
        // x: 10 (zigzag 20 = 0x14), y: 20 (zigzag 40 = 0x28)
        let payload = [0x80, 0x08, 0x14, 0x28];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Struct: Point { x: 10, y: 20 }");
    }

    #[test]
    fn test_decoder_nested_token_missing_and_error() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(0x500, "", "val: %d");

        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("A: $#%08x, B: %d").unwrap();

        // Missing payload: both missing / skipped
        let res = decoder.decode(&fmt, &[], "");
        assert!(!res.is_successful());
        assert_eq!(
            res.value_with_errors(),
            "A: <[$#%08x MISSING]>, B: <[%d SKIPPED]>"
        );

        // Unknown token: error placeholder
        let payload = [0x99, 0x99, 0x02];
        let res = decoder.decode(&fmt, &payload, "");
        assert!(!res.is_successful());
        assert_eq!(
            res.value_with_errors(),
            "A: <[$#%08x ERROR]>, B: <[%d SKIPPED]>"
        );
    }

    #[test]
    fn test_decoder_literal_token_and_domain() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(0x100, "", "custom");
        resolver.register(0x200, "custom", "lit=%d");

        let decoder = Decoder::new(&resolver);

        // Literal token: resolved string is treated as literal plain text (%d preserved, 0 args consumed).
        let fmt_literal = FormatString::parse_printf("Out: ${$#00000100}#00000200").unwrap();
        let res_literal = decoder.decode(&fmt_literal, &[], "");
        assert!(res_literal.is_successful());
        assert_eq!(res_literal.value(), "Out: lit=%d");

        // Variable token: resolved string is treated as a format string consuming args from payload.
        let fmt_var = FormatString::parse_printf("Out: ${$#00000100}#%08x").unwrap();
        // 0x200 zigzag encoded is 0x400 -> LEB128 [0x80, 0x08]; 7 zigzag encoded is 0x0e.
        let payload = [0x80, 0x08, 0x0e];
        let res_var = decoder.decode(&fmt_var, &payload, "");
        assert!(res_var.is_successful());
        assert_eq!(res_var.value(), "Out: lit=7");
    }

    #[test]
    fn test_decoder_base64_nested_token() {
        let mut resolver = MockTokenResolver::new();
        // Token 1 in default domain: "One"
        resolver.register(1, "", "One");
        // Token 2 in "custom" domain: "Two"
        resolver.register(2, "custom", "Two");

        let decoder = Decoder::new(&resolver);

        // $AQAAAA== is token 1 in base64
        let fmt = FormatString::parse_printf("Value: $AQAAAA==").unwrap();
        let res = decoder.decode(&fmt, &[], "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Value: One");

        // With explicit domain ${custom}AgAAAA== (token 2)
        let fmt = FormatString::parse_printf("Value: ${custom}AgAAAA==").unwrap();
        let res = decoder.decode(&fmt, &[], "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Value: Two");
    }

    #[test]
    fn test_decoder_base64_nested_token_with_payload() {
        let mut resolver = MockTokenResolver::new();
        // Token 10: "count=%d"
        resolver.register(10, "", "count=%d");

        let decoder = Decoder::new(&resolver);

        // Token 10 in LE bytes: [0x0a, 0x00, 0x00, 0x00]
        // int arg 42: zigzag 84 = [0x54]
        // Payload: [0x0a, 0x00, 0x00, 0x00, 0x54]
        // Base64 encoded: "CgAAAFQ="
        let fmt = FormatString::parse_printf("Result: $CgAAAFQ=").unwrap();
        let res = decoder.decode(&fmt, &[], "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Result: count=42");
    }

    #[test]
    fn test_decoder_base64_nested_token_resilience() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(1, "", "One");

        let decoder = Decoder::new(&resolver);

        // $123456== is unknown, but $AQAAAA== is token 1 ("One")
        let fmt = FormatString::parse_printf("$123456== and $AQAAAA==").unwrap();
        let res = decoder.decode(&fmt, &[], "");
        assert!(!res.is_successful());
        // value() preserves the unknown token without skipping the valid token
        assert_eq!(res.value(), "$123456== and One");
    }

    fn push_signed_varint(out: &mut Vec<u8>, val: i64) {
        let mut buf = [0u8; pw_varint::MAX_VARINT_SIZE_BYTES];
        let len = val.varint_encode(&mut buf).unwrap();
        out.extend_from_slice(&buf[..len]);
    }

    #[test]
    fn test_decoder_variable_nested_token_followed_by_parent_args_and_trailing_bytes() {
        let mut resolver = MockTokenResolver::new();
        resolver.register(10, "", "item=%d");
        let decoder = Decoder::new(&resolver);

        // Parent has a cursor-consuming variable nested token followed by another parent arg (`%d`).
        let fmt = FormatString::parse_printf("A: $#%08x, B: %d").unwrap();
        let mut payload = Vec::new();
        push_signed_varint(&mut payload, 10);
        push_signed_varint(&mut payload, 7);
        push_signed_varint(&mut payload, 99);

        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "A: item=7, B: 99");

        // Embedded Base64 literal token payload with extra unconsumed trailing bytes reports error.
        // Token 10 ([0x0a, 0, 0, 0]) + zigzag 42 ([0x54]) + extra byte ([0x01]) -> "CgAAAFQB"
        let fmt_extra = FormatString::parse_printf("Result: $CgAAAFQB").unwrap();
        let res_extra = decoder.decode(&fmt_extra, &[], "");
        assert!(!res_extra.is_successful());
        assert_eq!(res_extra.decoding_errors(), 1);

        // Unresolved variable nested token marks subsequent parent `%d` as `<[%d SKIPPED]>`.
        let fmt_unexp = FormatString::parse_printf("Nested: $#%08x, parent: %d").unwrap();
        let mut unexp_payload = Vec::new();
        push_signed_varint(&mut unexp_payload, 0x9999);
        push_signed_varint(&mut unexp_payload, 42);
        let res_unexp = decoder.decode(&fmt_unexp, &unexp_payload, "");
        assert!(!res_unexp.is_successful());
        assert_eq!(res_unexp.value(), "Nested: $#%08x, parent: %d");
        assert_eq!(
            res_unexp.value_with_errors(),
            "Nested: <[$#%08x ERROR]>, parent: <[%d SKIPPED]>"
        );
    }

    #[test]
    fn test_decoder_sign_extended_32bit_pointer_and_dynamic_width_overflow() {
        let resolver = MockTokenResolver::new();
        let decoder = Decoder::new(&resolver);

        // Sign-extended 32-bit pointer (>= 0x8000_0000: 0x8011_e0d0 as i32 as i64)
        let fmt_ptr = FormatString::parse_printf("%hhd %hd %hhu %hu %u %p").unwrap();
        let mut payload = Vec::new();
        for arg in [
            i64::from(i8::MIN),
            i64::from(i16::MIN),
            i64::from(u8::MAX),
            i64::from(u16::MAX),
            100,
            i64::from(0x8011_e0d0u32.cast_signed()),
        ] {
            push_signed_varint(&mut payload, arg);
        }
        let res_ptr = decoder.decode(&fmt_ptr, &payload, "");
        assert!(res_ptr.is_successful());
        assert_eq!(res_ptr.value(), "-128 -32768 255 65535 100 0x8011e0d0");

        // Dynamic '*' width exceeding u32::MAX marks error and skips following specifiers cleanly
        let fmt_dyn = FormatString::parse_printf("%*d %d").unwrap();
        let mut dyn_payload = Vec::new();
        push_signed_varint(&mut dyn_payload, i64::from(u32::MAX) + 1);
        push_signed_varint(&mut dyn_payload, 10);
        push_signed_varint(&mut dyn_payload, 20);
        let res_dyn = decoder.decode(&fmt_dyn, &dyn_payload, "");
        assert!(!res_dyn.is_successful());
        assert!(res_dyn.decoding_errors() >= 1);
        assert_eq!(res_dyn.value_with_errors(), "<[%*d ERROR]> <[%d SKIPPED]>");
    }

    #[test]
    fn test_decoder_field_len_boundary_at_max() {
        let resolver = MockTokenResolver::new();
        let decoder = Decoder::new(&resolver);
        let max = i64::from(MAX_FIELD_LEN);
        let max_usize = usize::try_from(MAX_FIELD_LEN).unwrap();

        let fmt_width = FormatString::parse_printf("%*d").unwrap();
        let mut pos_payload = Vec::new();
        push_signed_varint(&mut pos_payload, max);
        push_signed_varint(&mut pos_payload, 42);
        let res_pos = decoder.decode(&fmt_width, &pos_payload, "");
        assert!(res_pos.is_successful());
        let pos_val = res_pos.value();
        assert_eq!(pos_val.len(), max_usize);
        assert!(pos_val.ends_with("42"));

        let mut neg_payload = Vec::new();
        push_signed_varint(&mut neg_payload, -max);
        push_signed_varint(&mut neg_payload, 42);
        let res_neg = decoder.decode(&fmt_width, &neg_payload, "");
        assert!(res_neg.is_successful());
        let neg_val = res_neg.value();
        assert_eq!(neg_val.len(), max_usize);
        assert!(neg_val.starts_with("42"));

        let fmt_prec = FormatString::parse_printf("%.*d").unwrap();
        let mut prec_payload = Vec::new();
        push_signed_varint(&mut prec_payload, max);
        push_signed_varint(&mut prec_payload, 42);
        let res_prec = decoder.decode(&fmt_prec, &prec_payload, "");
        assert!(res_prec.is_successful());
        let prec_val = res_prec.value();
        assert_eq!(prec_val.len(), max_usize);
        assert!(prec_val.starts_with("000"));
        assert!(prec_val.ends_with("42"));
    }

    #[test]
    fn test_decoder_oversized_dynamic_width_and_precision_rejected() {
        let resolver = MockTokenResolver::new();
        let decoder = Decoder::new(&resolver);
        let over = i64::from(MAX_FIELD_LEN) + 1;

        for bad_width in [
            over,
            -over,
            i64::from(i32::MAX),
            i64::from(i32::MIN),
            i64::from(u32::MAX),
        ] {
            let fmt = FormatString::parse_printf("%*d %d").unwrap();
            let mut payload = Vec::new();
            push_signed_varint(&mut payload, bad_width);
            push_signed_varint(&mut payload, 10);
            push_signed_varint(&mut payload, 20);
            let res = decoder.decode(&fmt, &payload, "");
            assert!(!res.is_successful());
            assert_eq!(res.value(), "%*d %d");
            assert_eq!(res.value_with_errors(), "<[%*d ERROR]> <[%d SKIPPED]>");
        }

        for bad_prec in [over, i64::from(i32::MAX), i64::from(u32::MAX)] {
            let fmt = FormatString::parse_printf("%.*f %d").unwrap();
            let mut payload = Vec::new();
            push_signed_varint(&mut payload, bad_prec);
            payload.extend_from_slice(&1.5f32.to_le_bytes());
            push_signed_varint(&mut payload, 20);
            let res = decoder.decode(&fmt, &payload, "");
            assert!(!res.is_successful());
            assert_eq!(res.value(), "%.*f %d");
            assert_eq!(res.value_with_errors(), "<[%.*f ERROR]> <[%d SKIPPED]>");
        }

        let fmt_both = FormatString::parse_printf("%*.*d %d").unwrap();
        let mut both_payload = Vec::new();
        push_signed_varint(&mut both_payload, 4);
        push_signed_varint(&mut both_payload, over);
        push_signed_varint(&mut both_payload, 10);
        push_signed_varint(&mut both_payload, 20);
        let res_both = decoder.decode(&fmt_both, &both_payload, "");
        assert!(!res_both.is_successful());
        assert_eq!(
            res_both.value_with_errors(),
            "<[%*.*d ERROR]> <[%d SKIPPED]>"
        );
    }

    #[test]
    fn test_decoder_negative_dynamic_precision_semantics() {
        let resolver = MockTokenResolver::new();
        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf("%.*s %d").unwrap();

        for neg in [-1i64, i64::from(i32::MIN)] {
            let mut payload = Vec::new();
            push_signed_varint(&mut payload, neg);
            payload.push(5);
            payload.extend_from_slice(b"hello");
            push_signed_varint(&mut payload, 7);
            let res = decoder.decode(&fmt, &payload, "");
            assert!(res.is_successful());
            assert_eq!(res.value(), "hello 7");
        }

        let fmt_both = FormatString::parse_printf("%*.*d").unwrap();
        let mut neg_both_payload = Vec::new();
        push_signed_varint(&mut neg_both_payload, -4);
        push_signed_varint(&mut neg_both_payload, -1);
        push_signed_varint(&mut neg_both_payload, 7);
        let res_both = decoder.decode(&fmt_both, &neg_both_payload, "");
        assert!(res_both.is_successful());
        assert_eq!(res_both.value(), "7   ");

        let mut underflow_payload = Vec::new();
        push_signed_varint(&mut underflow_payload, i64::from(i32::MIN) - 1);
        underflow_payload.push(5);
        underflow_payload.extend_from_slice(b"hello");
        push_signed_varint(&mut underflow_payload, 7);
        let res = decoder.decode(&fmt, &underflow_payload, "");
        assert!(!res.is_successful());
        assert_eq!(res.value_with_errors(), "<[%.*s ERROR]> <[%d SKIPPED]>");
    }

    #[test]
    fn test_decoder_static_oversized_field_len_rejected() {
        let resolver = MockTokenResolver::new();
        let decoder = Decoder::new(&resolver);
        let over = u64::from(MAX_FIELD_LEN) + 1;

        for (spec, expected_err) in [
            (
                format!("%{over}d %d"),
                format!("<[%{over}d ERROR]> <[%d SKIPPED]>"),
            ),
            (
                format!("%.{over}d %d"),
                format!("<[%.{over}d ERROR]> <[%d SKIPPED]>"),
            ),
            (
                "%4294967295d %d".to_string(),
                "<[%4294967295d ERROR]> <[%d SKIPPED]>".to_string(),
            ),
        ] {
            let fmt = FormatString::parse_printf(&spec).unwrap();
            let mut payload = Vec::new();
            push_signed_varint(&mut payload, 10);
            push_signed_varint(&mut payload, 20);
            let res = decoder.decode(&fmt, &payload, "");
            assert!(!res.is_successful());
            assert_eq!(res.value(), spec);
            assert_eq!(res.value_with_errors(), expected_err);
        }

        let fmt_ok = FormatString::parse_printf(&format!("%{MAX_FIELD_LEN}d")).unwrap();
        let mut ok_payload = Vec::new();
        push_signed_varint(&mut ok_payload, 42);
        let res_ok = decoder.decode(&fmt_ok, &ok_payload, "");
        assert!(res_ok.is_successful());
        assert_eq!(
            res_ok.value().len(),
            usize::try_from(MAX_FIELD_LEN).unwrap()
        );
    }

    fn bit_field_resolver() -> MockTokenResolver {
        let mut resolver = MockTokenResolver::new();
        resolver.register(0, "::pw::Status", "OK");
        resolver.register(5, "::pw::Status", "NOT_FOUND");
        resolver.register(9, "::pw::Status", "<${D}#00000003>");
        resolver.register(0, "pw_status_message", "ZERO");
        resolver.register(0xfe8f_d640, "pw_status_message", ": No such key");
        resolver.register(0xaaaf_aa85, "enum_domain", "::pw::Status");
        resolver.register(0xbee7_f71f, "enum_domain", "pw_status_message");
        resolver.register(101, "enum_domain", "pw_status_message");
        resolver.register(3, "D", "three");
        resolver
    }

    #[test]
    fn test_decoder_bit_field_full_and_radix10() {
        let resolver = bit_field_resolver();
        let decoder = Decoder::new(&resolver);

        let fmt = FormatString::parse_printf(
            "Read failed: ${::pw::Status/5,pw_status_message}#%08x (%d)",
        )
        .unwrap();
        let mut payload = Vec::new();
        push_signed_varint(&mut payload, i64::from(0xfe8f_d645u32.cast_signed()));
        push_signed_varint(&mut payload, 42);
        let res = decoder.decode(&fmt, &payload, "");
        assert!(res.is_successful());
        assert_eq!(res.value(), "Read failed: NOT_FOUND: No such key (42)");

        // 10#%010d and 10#%010u outer specifiers and unsigned LEB128 varint fallback
        let fmt_dec =
            FormatString::parse_printf("${::pw::Status/5,pw_status_message}10#%010d").unwrap();
        let mut dec_payload = Vec::new();
        push_signed_varint(&mut dec_payload, i64::from(0xfe8f_d645u32.cast_signed()));
        let res_dec = decoder.decode(&fmt_dec, &dec_payload, "");
        assert!(res_dec.is_successful());
        assert_eq!(res_dec.value(), "NOT_FOUND: No such key");

        let fmt_udec =
            FormatString::parse_printf("${::pw::Status/5,pw_status_message}10#%010u").unwrap();
        let res_udec = decoder.decode(&fmt_udec, &dec_payload, "");
        assert!(res_udec.is_successful());
        assert_eq!(res_udec.value(), "NOT_FOUND: No such key");

        // Unsigned varint [0xa5, 0x01] -> 165 (0xa5), whereas zigzag 165 is -83 (0xb6_ffff_ffad)
        let unsigned_payload = [0xa5, 0x01];
        let res_unsigned = decoder.decode(&fmt_dec, &unsigned_payload, "");
        assert!(!res_unsigned.is_successful());
        assert_eq!(
            res_unsigned.value(),
            "NOT_FOUND${pw_status_message}#000000a0"
        );
    }

    #[test]
    fn test_decoder_bit_field_partial_and_none_keep_parent_args() {
        let resolver = bit_field_resolver();
        let decoder = Decoder::new(&resolver);
        let fmt = FormatString::parse_printf(
            "Read failed: ${::pw::Status/5,pw_status_message}#%08x (%d)",
        )
        .unwrap();

        // Low resolves, high fails
        let mut partial_payload = Vec::new();
        push_signed_varint(&mut partial_payload, 0xa5);
        push_signed_varint(&mut partial_payload, 7);
        let res_partial = decoder.decode(&fmt, &partial_payload, "");
        assert!(!res_partial.is_successful());
        assert_eq!(res_partial.decoding_errors(), 1);
        assert_eq!(
            res_partial.value(),
            "Read failed: NOT_FOUND${pw_status_message}#000000a0 (7)"
        );
        assert_eq!(
            res_partial.value_with_errors(),
            "Read failed: NOT_FOUND<[${pw_status_message}#000000a0 ERROR]> (7)"
        );

        // High resolves, low fails
        let mut partial_low_fail = Vec::new();
        push_signed_varint(
            &mut partial_low_fail,
            i64::from(0xfe8f_d647u32.cast_signed()),
        );
        push_signed_varint(&mut partial_low_fail, 8);
        let res_low_fail = decoder.decode(&fmt, &partial_low_fail, "");
        assert!(!res_low_fail.is_successful());
        assert_eq!(res_low_fail.decoding_errors(), 1);
        assert_eq!(
            res_low_fail.value(),
            "Read failed: ${::pw::Status}#00000007: No such key (8)"
        );
        assert_eq!(
            res_low_fail.value_with_errors(),
            "Read failed: <[${::pw::Status}#00000007 ERROR]>: No such key (8)"
        );

        // Neither field resolves -> keep raw token spec, record 1 error, parent %d still decodes
        let mut none_payload = Vec::new();
        push_signed_varint(&mut none_payload, 0xa7);
        push_signed_varint(&mut none_payload, 9);
        let res_none = decoder.decode(&fmt, &none_payload, "");
        assert!(!res_none.is_successful());
        assert_eq!(res_none.decoding_errors(), 1);
        assert_eq!(
            res_none.value(),
            "Read failed: ${::pw::Status/5,pw_status_message}#%08x (9)"
        );
        assert_eq!(
            res_none.value_with_errors(),
            "Read failed: <[${::pw::Status/5,pw_status_message}#%08x ERROR]> (9)"
        );
    }

    #[test]
    fn test_decoder_bit_field_zero_width_and_invalid_width() {
        let resolver = bit_field_resolver();
        let decoder = Decoder::new(&resolver);

        // Token 0 is registered in both domains, so 0-width skip prevents looking up ZERO / OK.
        let fmt_32 =
            FormatString::parse_printf("${::pw::Status/32,pw_status_message}#%08x").unwrap();
        let mut payload_32 = Vec::new();
        push_signed_varint(&mut payload_32, 5);
        let res_32 = decoder.decode(&fmt_32, &payload_32, "");
        assert!(res_32.is_successful());
        assert_eq!(res_32.value(), "NOT_FOUND");

        let fmt_0 = FormatString::parse_printf("${::pw::Status/0,pw_status_message}#%08x").unwrap();
        let mut payload_0 = Vec::new();
        push_signed_varint(&mut payload_0, i64::from(0xfe8f_d640u32.cast_signed()));
        let res_0 = decoder.decode(&fmt_0, &payload_0, "");
        assert!(res_0.is_successful());
        assert_eq!(res_0.value(), ": No such key");

        // Synthetic AST with low_bits > 32 returns DecodeError without shift panic
        let bad_fmt = FormatString {
            fragments: vec![FormatFragment::NestedToken(pw_format::NestedTokenSpec {
                prefix: '$',
                domain: NestedDomain::BitField {
                    low: SimpleNestedDomain::Literal("::pw::Status".to_string()),
                    low_bits: 33,
                    high: SimpleNestedDomain::Literal("pw_status_message".to_string()),
                },
                token: pw_format::NestedTokenValue::Literal(0xfe8f_d645),
                token_data: None,
                raw: "${::pw::Status/33,pw_status_message}#fe8fd645".to_string(),
            })],
        };
        let res_bad = decoder.decode(&bad_fmt, &[], "");
        assert!(!res_bad.is_successful());
        assert_eq!(res_bad.decoding_errors(), 1);
        assert_eq!(
            res_bad.value(),
            "${::pw::Status/33,pw_status_message}#fe8fd645"
        );
    }

    #[test]
    fn test_decoder_bit_field_nested_domains_and_errors() {
        let resolver = bit_field_resolver();
        let decoder = Decoder::new(&resolver);

        // Nested variable low domain + nested variable high domain + outer bit field token
        let fmt_dual =
            FormatString::parse_printf("Dual: ${${enum_domain}#%08x/5,${enum_domain}#%08x}#%08x")
                .unwrap();
        let mut dual_payload = Vec::new();
        push_signed_varint(&mut dual_payload, i64::from(0xaaaf_aa85u32.cast_signed()));
        push_signed_varint(&mut dual_payload, 101);
        push_signed_varint(&mut dual_payload, i64::from(0xfe8f_d649u32.cast_signed()));
        let res_dual = decoder.decode_with_domain_and_recursion(
            Cow::Borrowed(&fmt_dual),
            &dual_payload,
            "",
            "",
            4,
        );
        assert!(res_dual.is_successful());
        assert_eq!(res_dual.value(), "Dual: <three>: No such key");

        // Missing varint for variable bit field sets has_error and skips subsequent %d
        let fmt_missing =
            FormatString::parse_printf("${::pw::Status/5,pw_status_message}#%08x %d").unwrap();
        let res_missing = decoder.decode(&fmt_missing, &[], "");
        assert!(!res_missing.is_successful());
        assert_eq!(
            res_missing.value_with_errors(),
            "<[${::pw::Status/5,pw_status_message}#%08x MISSING]> <[%d SKIPPED]>"
        );

        // Unresolved LiteralToken domain in a literal bit field preserves subsequent %d
        let fmt_lit_bad_domain = FormatString::parse_printf(
            "${${enum_domain}#00000bad/5,pw_status_message}#fe8fd645 %d",
        )
        .unwrap();
        let mut lit_payload = Vec::new();
        push_signed_varint(&mut lit_payload, 99);
        let res_lit_bad = decoder.decode(&fmt_lit_bad_domain, &lit_payload, "");
        assert!(!res_lit_bad.is_successful());
        assert_eq!(res_lit_bad.decoding_errors(), 1);
        assert_eq!(
            res_lit_bad.value(),
            "${${enum_domain}#00000bad/5,pw_status_message}#fe8fd645 99"
        );

        // Partial LiteralToken domain resolution expands resolved inner domain(s)
        // both in text expansion and when preserving subsequent %d arguments.
        assert_eq!(
            decoder.expand_literal_tokens(
                "${${enum_domain}#aaafaa85/5,${enum_domain}#00000bad}#fe8fd645",
                "",
                '$',
                4,
            ),
            "${::pw::Status/5,${enum_domain}#00000bad}#fe8fd645"
        );
        assert_eq!(
            decoder.expand_literal_tokens(
                "${${enum_domain}#00000bad/5,${enum_domain}#bee7f71f}#fe8fd645",
                "",
                '$',
                4,
            ),
            "${${enum_domain}#00000bad/5,pw_status_message}#fe8fd645"
        );
        assert_eq!(
            decoder.expand_literal_tokens(
                "${${enum_domain}#aaafaa85/5,pw_status_message}#000000a7",
                "",
                '$',
                4,
            ),
            "${::pw::Status/5,pw_status_message}#000000a7"
        );

        let fmt_lit_partial_domain = FormatString::parse_printf(
            "${${enum_domain}#aaafaa85/5,${enum_domain}#00000bad}#fe8fd645 %d",
        )
        .unwrap();
        let res_lit_partial = decoder.decode(&fmt_lit_partial_domain, &lit_payload, "");
        assert!(!res_lit_partial.is_successful());
        assert_eq!(res_lit_partial.decoding_errors(), 1);
        assert_eq!(
            res_lit_partial.value(),
            "${::pw::Status/5,${enum_domain}#00000bad}#fe8fd645 99"
        );
    }
}
