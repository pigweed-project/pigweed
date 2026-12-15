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

// Verifies that pw_ghish Sphinx docs (`pw_ghish/*.rst`), AGENTS.md guides, and
// agent skills stay synchronized with the Go implementation: every
// `ProjectConfig` struct tag is documented in `project_setup.rst`, every
// non-hidden Cobra command/subcommand (including `wt`) is documented in its
// `.rst` page, every documented `GHISH_*` env var is declared in
// `allowedEnvVars` (or the wrapper/live allowlist), and no legacy names or
// stale `git config ghish.*` instructions remain.

package pw_ghish

import (
	"os"
	"path/filepath"
	"reflect"
	"regexp"
	"strings"
	"testing"
)

func forEachDocLines(t *testing.T, fn func(path string, lines []string)) {
	t.Helper()
	rstFiles, err := filepath.Glob("*.rst")
	if err != nil {
		t.Fatalf("filepath.Glob(*.rst): %v", err)
	}
	if len(rstFiles) == 0 {
		t.Fatal("filepath.Glob(*.rst) returned 0 files")
	}
	paths := append(rstFiles,
		"AGENTS.md",
		filepath.Join("..", "AGENTS.md"),
		filepath.Join("..", ".agents", "skills", "ghish", "SKILL.md"),
		filepath.Join("..", ".agents", "skills", "manual-cli-test", "SKILL.md"),
		filepath.Join("..", ".agents", "skills", "worktree", "SKILL.md"),
		filepath.Join("..", ".agents", "agents", "ghish_security_reviewer.md"),
		filepath.Join("..", ".agents", "agents", "go_ghish_reviewer.md"),
	)
	for _, path := range paths {
		data, err := os.ReadFile(path)
		if err != nil {
			t.Errorf("os.ReadFile(%q): %v", path, err)
			continue
		}
		fn(path, strings.Split(string(data), "\n"))
	}
}

var (
	rstSectionHeaderRe = regexp.MustCompile("(?m)^``\\[([a-z0-9_.]+)\\]``")
	rstNextHeadingRe   = regexp.MustCompile(`(?m)^(?:[^\n]+\n={4,}|-{4,}\n[^\n]+\n-{4,})$`)
)

// projectSetupSectionSlice extracts the slice of project_setup.rst covering
// `[section]` (and any `[section.*]` sub-tables) up to the next sibling section
// or enclosing heading.
func projectSetupSectionSlice(rst, section string) (string, bool) {
	matches := rstSectionHeaderRe.FindAllStringSubmatchIndex(rst, -1)
	start, end := -1, len(rst)
	for _, match := range matches {
		name := rst[match[2]:match[3]]
		if start < 0 {
			if name == section {
				start = match[0]
			}
			continue
		}
		if !strings.HasPrefix(name, section+".") {
			end = match[0]
			break
		}
	}
	if start < 0 {
		return "", false
	}
	slice := rst[start:end]
	if heading := rstNextHeadingRe.FindStringIndex(slice); heading != nil {
		slice = slice[:heading[0]]
	}
	return slice, true
}

// TestDocSync_ProjectConfigTOMLKeysDocumented reflects over ProjectConfig in
// project_config.go and verifies that every section and key is documented in
// pw_ghish/project_setup.rst.
func TestDocSync_ProjectConfigTOMLKeysDocumented(t *testing.T) {
	setupRSTBytes, err := os.ReadFile("project_setup.rst")
	if err != nil {
		t.Fatalf("os.ReadFile(project_setup.rst): %v", err)
	}
	setupRST := string(setupRSTBytes)

	rootType := reflect.TypeFor[ProjectConfig]()
	for i := range rootType.NumField() {
		sectionField := rootType.Field(i)
		sectionTag, _, _ := strings.Cut(sectionField.Tag.Get("toml"), ",")
		if sectionTag == "" || sectionTag == "-" {
			continue
		}

		sectionRST, ok := projectSetupSectionSlice(setupRST, sectionTag)
		if !ok {
			t.Errorf("project_setup.rst is missing documentation for TOML config section [%s]", sectionTag)
			continue
		}

		sectionType := sectionField.Type
		if sectionType.Kind() != reflect.Struct {
			continue
		}
		for j := range sectionType.NumField() {
			field := sectionType.Field(j)
			keyTag, _, _ := strings.Cut(field.Tag.Get("toml"), ",")
			if keyTag == "" || keyTag == "-" {
				continue
			}
			if !strings.Contains(sectionRST, "``"+keyTag+"``") && !strings.Contains(sectionRST, "["+sectionTag+"."+keyTag+"]") {
				t.Errorf("project_setup.rst is missing documentation for TOML config key %q (in [%s])", keyTag, sectionTag)
			}
		}
	}
}

// TestDocSync_SubcommandsDocumentedInRST walks RootCmd and verifies that every
// non-hidden command family and subcommand is documented in its corresponding
// pw_ghish/*.rst reference file.
func TestDocSync_SubcommandsDocumentedInRST(t *testing.T) {
	setupRootCmdHelp()
	setupRootAliases()

	familyRSTFile := map[string]string{
		"pr":    "pr.rst",
		"run":   "run.rst",
		"issue": "issue.rst",
		"auth":  "auth.rst",
		"hook":  "hook.rst",
		"sense": "sense.rst",
		"wt":    "worktree.rst",
	}

	rstContents := make(map[string]string)
	for _, filename := range familyRSTFile {
		data, err := os.ReadFile(filename)
		if err != nil {
			t.Fatalf("os.ReadFile(%q): %v", filename, err)
		}
		rstContents[filename] = string(data)
	}

	visited := make(map[string]bool, len(familyRSTFile))
	for _, top := range RootCmd.Commands() {
		if top.Hidden || top.Name() == "help" || top.Name() == "completion" {
			continue
		}
		rstFile, ok := familyRSTFile[top.Name()]
		if !ok {
			// Root-level aliases (view, diff, checks, status, push, agent) are
			// documented in subcommands.rst.
			subRSTBytes, err := os.ReadFile("subcommands.rst")
			if err != nil {
				t.Fatalf("os.ReadFile(subcommands.rst): %v", err)
			}
			if !strings.Contains(string(subRSTBytes), top.Name()) {
				t.Errorf("root command/alias %q is not documented in subcommands.rst", top.Name())
			}
			continue
		}
		visited[top.Name()] = true

		content := rstContents[rstFile]
		for _, sub := range top.Commands() {
			// `pr sense` and `wt sense` are aliases for the top-level `gh sense`
			// command, documented on its dedicated `sense.rst` page.
			if sub.Hidden || sub.Name() == "help" || sub.Name() == "sense" {
				continue
			}
			expectedPhrase := top.Name() + " " + sub.Name()
			if !strings.Contains(content, expectedPhrase) {
				t.Errorf("subcommand %q is not documented in %s", expectedPhrase, rstFile)
			}
		}
	}
	for family, rstFile := range familyRSTFile {
		if !visited[family] {
			t.Errorf("command family %q (%s) was not registered on RootCmd", family, rstFile)
		}
	}
}

var (
	legacyDocNamingRe = regexp.MustCompile(`(?i)\bgh-ish\b|\bpw-ghish\b|\bgerrit-cli\b|GH_ISH_|\b_?PW_GH_|\.config/pw_ghish|\.cache/pw_ghish|(?:XDG_(?:CONFIG_HOME|CACHE_HOME|RUNTIME_DIR)|TMPDIR|Caches|<runtime_base>)/pw_ghish|pigweed/gh/cipd|\.local/share/ghish`)
	legacyGitConfigRe = regexp.MustCompile(`(?i)git config(?:\s+--[\w-]+)*\s+ghish\.|\bghish\.(?:auth(?:mode)?|gerrit|ci|issue|bugs|worktree|oncall|shortlink|quotaproject|blockrawpush)\b`)
	ghishEnvVarRe     = regexp.MustCompile(`\bGHISH_[A-Z0-9_]+\b`)
)

// legacyDocShimExempt reports whether line idx (0-based) in a doc file is
// covered by a nearby b/586589869 rollout annotation (allowing blank lines
// between an RST comment and the directive/paragraph it annotates).
//
// TODO: b/586589869 - Remove this exemption once rollout shims are deleted.
func legacyDocShimExempt(lines []string, idx int) bool {
	start := max(0, idx-5)
	for i := idx; i >= start; i-- {
		if strings.Contains(lines[i], legacyShimMarker) {
			return true
		}
	}
	return false
}

// TestDocSync_ConsistentNaming verifies that pw_ghish RST documentation,
// AGENTS.md, and matching agent skills/reviewers use canonical `ghish` /
// `GHISH_*` / `~/.config/ghish` / `~/.cache/ghish` naming.
func TestDocSync_ConsistentNaming(t *testing.T) {
	forEachDocLines(t, func(path string, lines []string) {
		for i, line := range lines {
			if !legacyDocShimExempt(lines, i) {
				if match := legacyDocNamingRe.FindString(line); match != "" {
					t.Errorf("%s:%d: contains legacy name %q; use canonical ghish / GHISH_* naming", path, i+1, match)
				}
			}
			if match := legacyGitConfigRe.FindString(line); match != "" {
				t.Errorf("%s:%d: contains removed git-config key %q; configure via TOML (.ghish.toml / ~/.config/ghish/config.toml)", path, i+1, match)
			}
		}
	})
}

// TestDocSync_EnvVarsRegistered verifies that every GHISH_* environment
// variable mentioned in docs, guides, and skills is declared in allowedEnvVars
// (or the ./gh wrapper / live test allowlist).
func TestDocSync_EnvVarsRegistered(t *testing.T) {
	// Doc-referenced subset of ./gh shell wrapper and live_test.go variables
	// (intentionally not exhaustive over undocumented test-only toggles).
	docOnlyVars := map[string]bool{
		"GHISH_FORCE_BUILD":  true,
		"GHISH_BIN":          true,
		"GHISH_CIPD_VERSION": true,
		"GHISH_INTERACTIVE":  true,
	}
	seen := make(map[string]bool, len(docOnlyVars))
	forEachDocLines(t, func(path string, lines []string) {
		for i, line := range lines {
			for _, envVar := range ghishEnvVarRe.FindAllString(line, -1) {
				if !allowedEnvVars[envVar] && !docOnlyVars[envVar] {
					t.Errorf("%s:%d: unregistered env var %q (not in allowedEnvVars or wrapper/live-test allowlist)", path, i+1, envVar)
				}
				if docOnlyVars[envVar] {
					seen[envVar] = true
				}
			}
		}
	})
	for envVar := range docOnlyVars {
		if !seen[envVar] {
			t.Errorf("docOnlyVars entry %q is not referenced in any doc; remove it", envVar)
		}
	}
}
