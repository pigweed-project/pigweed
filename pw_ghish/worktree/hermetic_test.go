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

package worktree

import (
	"fmt"
	"os"
	"path/filepath"
	"testing"
)

// TestMain isolates HOME, XDG_CONFIG_HOME, and global Git config so worktree
// tests never read the developer's ~/.config/ghish/config.toml.
func TestMain(m *testing.M) {
	homeDir, err := os.MkdirTemp("", "ghish-worktree-home-*")
	if err != nil {
		fmt.Fprintf(os.Stderr, "worktree test: MkdirTemp: %v\n", err)
		os.Exit(1)
	}
	os.Setenv("HOME", homeDir)
	os.Setenv("XDG_CONFIG_HOME", filepath.Join(homeDir, ".config"))
	os.Setenv("GIT_CONFIG_GLOBAL", os.DevNull)
	os.Setenv("GIT_CONFIG_NOSYSTEM", "1")
	code := m.Run()
	_ = os.RemoveAll(homeDir)
	os.Exit(code)
}
