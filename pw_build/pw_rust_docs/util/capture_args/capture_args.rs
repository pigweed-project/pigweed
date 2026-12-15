// Copyright 2025 The Pigweed Authors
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

use std::env;
use std::fs::File;
use std::io::{BufRead, BufReader, Write};

fn expand_arg(arg: &str, output: &mut Vec<String>) {
    if let Some(param_path) = arg.strip_prefix('@') {
        if let Ok(file) = File::open(param_path) {
            let reader = BufReader::new(file);
            for line in reader.lines() {
                let line =
                    line.unwrap_or_else(|_| panic!("Failed to read line from {}", param_path));
                expand_arg(&line, output);
            }
            return;
        }
    }
    output.push(arg.to_string());
}

// Simple utility to capture command line arguments and write them to a file.
pub fn main() {
    let file_name = env::var("OUTPUT_FILE")
        .expect("OUTPUT_FILE environment variable should be set by _pw_rust_docs_impl");
    let mut file = File::create(&file_name)
        .unwrap_or_else(|_| panic!("Should be able to create {}", file_name));

    // Write command line args, skipping the first (our executable path), to
    // `OUTPUT_FILE` separated by newlines.
    let mut expanded_args = Vec::new();
    for arg in env::args().skip(1) {
        expand_arg(&arg, &mut expanded_args);
    }
    writeln!(&mut file, "{}", expanded_args.join("\n"))
        .unwrap_or_else(|_| panic!("Should be able to write to {}", file_name));
}
