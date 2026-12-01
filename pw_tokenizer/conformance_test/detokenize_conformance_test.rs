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

//! Cross-language conformance test runner for the Rust `pw_tokenizer` detokenizer.
//!
//! Test cases are authored in `detokenize_cases.yaml`, rendered into per-case
//! `#[test]` functions via `generate_detokenize_cases.py` and
//! `detokenize_cases.rs.jinja`, and evaluated against `Detokenizer` (in both
//! on-demand and pre-parsed modes) to verify Rust detokenization behavior
//! against shared conformance expectations across:
//! - Text detokenization (Base10, Base16, and Base64 nested tokens, custom prefixes,
//!   nested domain resolution, and bounded recursion passes).
//! - Binary payload detokenization (`is_ok` status, `best_string()`,
//!   `best_string_with_errors()`, `remaining_bytes()`, and `decoding_errors()`).
//! - Token collision tie-breaking (`is_successful()`, `remaining_bytes == 0`,
//!   fewest `total_errors()`, largest `argument_count()`, and `date_removed`
//!   timestamp precedence).

use pw_tokenizer::detokenize::{Database, Detokenizer};

include!("detokenize_cases.rs");

fn build_detokenizer_modes(
    entries: &[TokenDatabaseEntry],
    prefix: char,
) -> [(&'static str, Detokenizer); 2] {
    let mut db = Database::new();
    for entry in entries {
        db.add_entry(
            entry.domain,
            entry.token,
            entry.format_string.to_string(),
            entry.date_removed.to_string(),
        );
    }
    [
        ("on-demand", Detokenizer::with_prefix(db.clone(), prefix)),
        (
            "preparsed",
            Detokenizer::with_prefix(db, prefix).with_preparsed_format_strings(),
        ),
    ]
}

fn check_text_case(suite_name: &str, database: &[TokenDatabaseEntry], tc: &TextDetokenizeTestCase) {
    let mut failures = Vec::new();
    for (mode, detok) in build_detokenizer_modes(database, tc.prefix) {
        let actual = detok.detokenize_text_with_domain(tc.input_text, tc.domain);
        if actual != tc.expected_output {
            failures.push(format!(
                "({mode}) failed:\n  input:    {:?}\n  expected: {:?}\n  actual:   {actual:?}",
                tc.input_text, tc.expected_output
            ));
        }
    }
    if !failures.is_empty() {
        panic!(
            "Suite '{suite_name}' text case '{}' failed:\n{}",
            tc.test_id,
            failures.join("\n\n")
        );
    }
}

fn verify_binary_mode(
    mode: &str,
    tc: &BinaryDetokenizeTestCase,
    detok: &Detokenizer,
    failures: &mut Vec<String>,
) {
    let res = detok.detokenize_with_domain(tc.input_data, tc.domain);
    let best_string = res.best_string();
    if res.is_ok != tc.is_ok {
        failures.push(format!(
            "({mode}) is_ok mismatch:\n  expected: {}\n  actual:   {}\n  best_string: {:?}",
            tc.is_ok, res.is_ok, best_string
        ));
    }
    if best_string != tc.expected_output {
        failures.push(format!(
            "({mode}) output mismatch:\n  expected: {:?}\n  actual:   {:?}",
            tc.expected_output, best_string
        ));
    }
    if let Some(expected) = tc.expected_output_with_errors {
        let actual = res.best_string_with_errors();
        if actual != expected {
            failures.push(format!(
                "({mode}) output_with_errors mismatch:\n  expected: {expected:?}\n  actual:   {actual:?}",
            ));
        }
    } else if tc.is_ok {
        let actual = res.best_string_with_errors();
        if actual != tc.expected_output {
            failures.push(format!(
                "({mode}) output_with_errors mismatch when is_ok is true:\n  expected: {:?}\n  actual:   {actual:?}",
                tc.expected_output,
            ));
        }
    }
    if let Some(expected_rem) = tc.expected_remaining_bytes {
        if u32::try_from(res.remaining_bytes()) != Ok(expected_rem) {
            failures.push(format!(
                "({mode}) remaining_bytes mismatch:\n  expected: {expected_rem}\n  actual:   {}",
                res.remaining_bytes()
            ));
        }
    } else if tc.is_ok && res.remaining_bytes() != 0 {
        failures.push(format!(
            "({mode}) remaining_bytes mismatch: expected 0 when is_ok is true, got {}",
            res.remaining_bytes()
        ));
    }
    if let Some(expected_errs) = tc.expected_decoding_errors {
        if u32::try_from(res.decoding_errors()) != Ok(expected_errs) {
            failures.push(format!(
                "({mode}) decoding_errors mismatch:\n  expected: {expected_errs}\n  actual:   {}",
                res.decoding_errors()
            ));
        }
    } else if tc.is_ok && res.decoding_errors() != 0 {
        failures.push(format!(
            "({mode}) decoding_errors mismatch: expected 0 when is_ok is true, got {}",
            res.decoding_errors()
        ));
    }
}

fn check_binary_case(
    suite_name: &str,
    database: &[TokenDatabaseEntry],
    tc: &BinaryDetokenizeTestCase,
) {
    let mut failures = Vec::new();
    for (mode, detok) in build_detokenizer_modes(database, '$') {
        verify_binary_mode(mode, tc, &detok, &mut failures);
    }
    if !failures.is_empty() {
        panic!(
            "Suite '{suite_name}' binary case '{}' failed:\n{}",
            tc.test_id,
            failures.join("\n\n")
        );
    }
}
