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

package pw_ghish

import (
	"bytes"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"testing"

	"github.com/google/go-cmp/cmp"
	"github.com/spf13/cobra"
)

func TestLoadConfig_TwoFilePrecedenceAndMerging(t *testing.T) {
	writeTestUserConfig(t, `
[auth]
mode = "community"

[gerrit.shortlinks]
"shared/" = "user-review.googlesource.com"
"userrev" = "personal-review.googlesource.com"

[worktree]
ide_sync = false
`)

	repoRoot := t.TempDir()
	subDir := filepath.Join(repoRoot, "pkg", "sub")
	gitDir := filepath.Join(repoRoot, ".git")
	for _, d := range []string{subDir, gitDir} {
		if err := os.MkdirAll(d, 0o755); err != nil {
			t.Fatal(err)
		}
	}
	repoTOML := `
[gerrit]
host = "repo-review.googlesource.com"
project = "acme/repo"
remote = "goog"
default_branch = "dev"
submodule_policy = "require-pushed"
forbid_topics = true

[gerrit.shortlinks]
"shared" = "repo-review.googlesource.com"
"reporev" = "repo-review.googlesource.com"

[ci]
buildbucket_project = "acme"
providers = ["buildbucket", "busytown"]
hide_tag_filters = ["hide-in-gerrit:subbuild"]
local_presubmit_hint = "./pw presubmit"

[issue]
host = "issues.acme.dev"
default_component = 12345
trailer_format = "Bug: {id}"

[worktree]
enabled = false
disabled_hint = "Use 'fx worktree' instead."
slot_prefix = "ac"
`
	if err := os.WriteFile(filepath.Join(repoRoot, ".ghish.toml"), []byte(repoTOML), 0o644); err != nil {
		t.Fatal(err)
	}
	// Subdirectory .ghish.toml files must be ignored (only repo-root is loaded).
	if err := os.WriteFile(filepath.Join(subDir, ".ghish.toml"), []byte("[gerrit]\nhost = \"subdir-ignored.example.com\"\n"), 0o644); err != nil {
		t.Fatal(err)
	}

	got, err := LoadConfig(subDir)
	if err != nil {
		t.Fatalf("LoadConfig() failed: %v", err)
	}
	if got.Auth.Mode != AuthModeCommunity {
		t.Errorf("Auth.Mode = %q, want %q", got.Auth.Mode, AuthModeCommunity)
	}
	if got.Gerrit.Host != "repo-review.googlesource.com" || got.Gerrit.Remote != "goog" || got.Gerrit.DefaultBranch != "dev" || !got.Gerrit.ForbidTopics {
		t.Errorf("unexpected Gerrit settings: %+v", got.Gerrit)
	}
	wantShortlinks := map[string]string{
		"shared/":  "repo-review.googlesource.com",
		"userrev/": "personal-review.googlesource.com",
		"reporev/": "repo-review.googlesource.com",
	}
	if diff := cmp.Diff(wantShortlinks, got.Gerrit.Shortlinks); diff != "" {
		t.Errorf("Shortlinks mismatch (-want +got):\n%s", diff)
	}
	if got.CI.BuildbucketProject != "acme" || !slices.Equal(got.CI.Providers, []string{"buildbucket", "busytown"}) {
		t.Errorf("unexpected CI settings: %+v", got.CI)
	}
	if got.Issue.Host != "issues.acme.dev" || got.Issue.DefaultComponent != 12345 || got.Issue.TrailerFormat != "Bug: {id}" {
		t.Errorf("unexpected Issue settings: %+v", got.Issue)
	}
	if got.Worktree.Enabled || got.Worktree.IDESync || got.Worktree.SlotPrefix != "ac" {
		t.Errorf("unexpected Worktree settings: %+v", got.Worktree)
	}
}

func TestLoadConfig_ScopeAndValidationErrors(t *testing.T) {
	tests := []struct {
		name    string
		scope   configScope
		toml    string
		wantErr string
	}{
		{"syntax error with line", scopeRepo, "[gerrit]\nhost = \"unterminated\n", ":2:"},
		{"type mismatch", scopeRepo, "[issue]\ndefault_component = \"not-an-int\"\n", "default_component"},
		{"user-scoped auth.mode in repo", scopeRepo, "[auth]\nmode = \"googler\"\n", "user-scoped"},
		{"user-scoped mixed-case auth.Mode in repo", scopeRepo, "[auth]\nMode = \"googler\"\n", "user-scoped"},
		{"user-scoped ide_sync in repo", scopeRepo, "[worktree]\nide_sync = false\n", "user-scoped"},
		{"repo-scoped gerrit.host in user config", scopeUser, "[gerrit]\nhost = \"example-review.googlesource.com\"\n", "repo-scoped"},
		{"repo-scoped gerrit.remote in user config", scopeUser, "[gerrit]\nremote = \"goog\"\n", "repo-scoped"},
		{"repo-scoped worktree.enabled in user config", scopeUser, "[worktree]\nenabled = false\n", "repo-scoped"},
		{"option-like gerrit.remote", scopeRepo, "[gerrit]\nremote = \"--upload-pack=evil\"\n", "invalid gerrit.remote"},
		{"invalid submodule_policy", scopeRepo, "[gerrit]\nsubmodule_policy = \"deny\"\n", "invalid gerrit.submodule_policy"},
		{"invalid ci.providers", scopeRepo, "[ci]\nproviders = [\"luci\"]\n", "invalid ci.providers"},
		{"invalid issue.host", scopeRepo, "[issue]\nhost = \"issues.acme.dev/extra/path\"\n", "invalid issue.host"},
		{"empty shortlink host", scopeRepo, "[gerrit.shortlinks]\n\"acmer\" = \"\"\n", "invalid gerrit.shortlinks"},
		{"empty shortlink prefix", scopeRepo, "[gerrit.shortlinks]\n\" / \" = \"acme-review.googlesource.com\"\n", "invalid gerrit.shortlinks"},
		{"negative default_component", scopeRepo, "[issue]\ndefault_component = -1\n", "invalid issue.default_component"},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			repoRoot := t.TempDir()
			gitDir := filepath.Join(repoRoot, ".git")
			if err := os.MkdirAll(gitDir, 0o755); err != nil {
				t.Fatal(err)
			}
			var target string
			if tc.scope == scopeUser {
				target = writeTestUserConfig(t, tc.toml)
			} else {
				target = filepath.Join(repoRoot, ".ghish.toml")
				if err := os.WriteFile(target, []byte(tc.toml), 0o644); err != nil {
					t.Fatal(err)
				}
			}
			_, err := LoadConfig(repoRoot)
			if err == nil || !strings.Contains(err.Error(), tc.wantErr) || !strings.Contains(err.Error(), target) {
				t.Errorf("LoadConfig() err = %v, want substrings %q and %q", err, tc.wantErr, target)
			}
		})
	}
}

func TestLoadConfig_AllFieldsDeclareValidScope(t *testing.T) {
	if len(settingScopeByKey) == 0 {
		t.Fatal("settingScopeByKey is empty")
	}
	for key, scope := range settingScopeByKey {
		if scope != scopeRepo && scope != scopeUser && scope != scopeBoth {
			t.Errorf("ProjectConfig key %q has scope %q, want %q, %q, or %q", key, scope, scopeRepo, scopeUser, scopeBoth)
		}
	}
}

func TestLoadConfig_NormalizationEmptySliceAndNonGitDir(t *testing.T) {
	if want := []string{"hide-in-gerrit:subbuild"}; !slices.Equal(DefaultProjectConfig().CI.HideTagFilters, want) {
		t.Fatalf("default HideTagFilters = %v, want %v", DefaultProjectConfig().CI.HideTagFilters, want)
	}
	writeTestUserConfig(t, "[auth]\nmode = \" GOOGLER \"\n")
	repoRoot := t.TempDir()
	repoTOML := "[gerrit]\nremote = \" origin \"\n[ci]\nproviders = [\" BuildBucket \"]\nhide_tag_filters = []\n"
	if err := os.WriteFile(filepath.Join(repoRoot, ".ghish.toml"), []byte(repoTOML), 0o644); err != nil {
		t.Fatal(err)
	}

	got, err := LoadConfig(repoRoot)
	if err != nil {
		t.Fatalf("LoadConfig() failed: %v", err)
	}
	if got.Auth.Mode != AuthModeGoogler || got.Gerrit.Remote != "origin" || !slices.Equal(got.CI.Providers, []string{"buildbucket"}) {
		t.Errorf("unnormalized fields: auth=%q remote=%q providers=%q", got.Auth.Mode, got.Gerrit.Remote, got.CI.Providers)
	}
	if got.CI.HideTagFilters == nil || len(got.CI.HideTagFilters) != 0 {
		t.Errorf("HideTagFilters = %#v, want non-nil empty slice", got.CI.HideTagFilters)
	}
}

func TestLoadConfig_UnknownKeysWarnOnceToStderr(t *testing.T) {
	repoRoot := t.TempDir()
	tomlContent := "[gerrit]\nhost = \"example-review.googlesource.com\"\nfuture_flag = true\n[hosts.pigweed]\nremote = \"origin\"\n[[future_items]]\nname = \"x\"\n"
	if err := os.WriteFile(filepath.Join(repoRoot, ".ghish.toml"), []byte(tomlContent), 0o644); err != nil {
		t.Fatal(err)
	}
	cmd := &cobra.Command{}
	var stderr bytes.Buffer
	cmd.SetErr(&stderr)
	SetConfig(cmd, &Config{CWD: repoRoot, Git: &MockGitRunner{}})

	if _, err := LoadCommandProjectConfig(cmd); err != nil {
		t.Fatalf("LoadCommandProjectConfig() failed: %v", err)
	}
	if _, err := LoadCommandProjectConfig(cmd); err != nil {
		t.Fatalf("second LoadCommandProjectConfig() failed: %v", err)
	}
	out := stderr.String()
	for _, wantKey := range []string{"gerrit.future_flag", "hosts.pigweed.remote", "future_items.name"} {
		if count := strings.Count(out, wantKey); count != 1 {
			t.Errorf("stderr mentioned %q %d times, want 1\n%s", wantKey, count, out)
		}
	}
	if !strings.Contains(out, GlyphWarn) {
		t.Errorf("stderr missing %q prefix:\n%s", GlyphWarn, out)
	}
}

func TestLoadConfig_AuthModeRecoveryAndHelpers(t *testing.T) {
	ResetAuthTokenCaches()
	t.Cleanup(ResetAuthTokenCaches)
	userCfgPath := writeTestUserConfig(t, "[auth]\nmode = \"bogus\"\n")
	setAuthModeFlag(t, "")
	cfg := &Config{Git: &MockGitRunner{}}
	if _, _, err := ResolveAuthMode(t.Context(), cfg); err == nil || ExitCodeFor(err) != ExitCodeAuth || !strings.Contains(err.Error(), userCfgPath) {
		t.Fatalf("ResolveAuthMode(bogus) = %v (exit %d), want ExitCodeAuth mentioning %q", err, ExitCodeFor(err), userCfgPath)
	}
	setAuthModeFlag(t, "googler")
	if mode, reason, err := ResolveAuthMode(t.Context(), cfg); err != nil || mode != AuthModeGoogler || reason != "--auth-mode=googler" {
		t.Errorf("recovery = (%q, %q, %v), want (googler, --auth-mode=googler, nil)", mode, reason, err)
	}

	// Malformed .ghish.toml fails fast even for explicit numeric CL targets.
	badRepo := t.TempDir()
	if err := os.WriteFile(filepath.Join(badRepo, ".ghish.toml"), []byte("[auth]\nmode = \"googler\"\n"), 0o644); err != nil {
		t.Fatal(err)
	}
	cmd := &cobra.Command{}
	SetConfig(cmd, &Config{CWD: badRepo, Git: &MockGitRunner{}})
	if _, err := ResolveTargetChangeID(t.Context(), cmd, []string{"12345"}); err == nil || !strings.Contains(err.Error(), "user-scoped") {
		t.Errorf("ResolveTargetChangeID(bad .ghish.toml) = %v, want user-scoped error", err)
	}

	pcfg := DefaultProjectConfig()
	pcfg.Issue.Host = "https://issues.pigweed.dev/"
	if err := pcfg.Validate(); err != nil {
		t.Fatalf("Validate() failed: %v", err)
	}
	if pcfg.Issue.Host != "issues.pigweed.dev" {
		t.Errorf("normalized Issue.Host = %q, want %q", pcfg.Issue.Host, "issues.pigweed.dev")
	}
	if got := pcfg.IssueWebURL(42); got != "https://issues.pigweed.dev/issues/42" {
		t.Errorf("IssueWebURL(42) = %q", got)
	}
	if got, err := ResolveBugTrailerFormat(t.Context(), nil); err != nil || got != "Bug: b/{id}" {
		t.Errorf("ResolveBugTrailerFormat(nil) = (%q, %v)", got, err)
	}

	// Custom shortlinks registered by LoadProjectConfig match longest-prefix-first.
	shortlinkRepo := t.TempDir()
	shortlinkTOML := "[gerrit.shortlinks]\n\"acmer\" = \"acme-review.googlesource.com\"\n\"acmer/i\" = \"acme-internal-review.googlesource.com\"\n"
	if err := os.WriteFile(filepath.Join(shortlinkRepo, ".ghish.toml"), []byte(shortlinkTOML), 0o644); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { SetCustomShortlinks(nil) })
	shortlinkCfg := &Config{CWD: shortlinkRepo, Git: &MockGitRunner{}}
	loadedShortlinks, err := shortlinkCfg.LoadProjectConfig(t.Context())
	if err != nil {
		t.Fatalf("LoadProjectConfig(shortlinks): %v", err)
	}
	if got := loadedShortlinks.ShortlinkForHost("acme-review.googlesource.com"); got != "acmer/" {
		t.Errorf("ShortlinkForHost(acme) = %q, want %q", got, "acmer/")
	}
	if got := loadedShortlinks.ShortlinkForHost(""); got != "" {
		t.Errorf("ShortlinkForHost(\"\") = %q, want empty", got)
	}
	if p := ParseChangeTarget("acmer/i/999"); p.Host != "acme-internal-review.googlesource.com" || p.ChangeID != "999" {
		t.Errorf("ParseChangeTarget(acmer/i/999) = %+v", p)
	}
	if p := ParseChangeTarget("go/acmer/123/2"); p.Host != "acme-review.googlesource.com" || p.ChangeID != "123" || p.Revision != "2" {
		t.Errorf("ParseChangeTarget(go/acmer/123/2) = %+v", p)
	}
}

func TestConfig_PreSeededAndConcurrentLoad(t *testing.T) {
	repoRoot := t.TempDir()
	if err := os.WriteFile(filepath.Join(repoRoot, ".ghish.toml"), []byte("[gerrit]\nproject = \"from-disk\"\n"), 0o644); err != nil {
		t.Fatal(err)
	}

	seeded := DefaultProjectConfig()
	seeded.Gerrit.Project = "pre-seeded"
	cfg := &Config{CWD: repoRoot, Git: &MockGitRunner{}, ProjectConfig: seeded}
	got, err := cfg.LoadProjectConfig(t.Context())
	if err != nil {
		t.Fatalf("LoadProjectConfig(seeded): %v", err)
	}
	if got != seeded || got.Gerrit.Project != "pre-seeded" {
		t.Errorf("pre-seeded ProjectConfig clobbered: got %+v", got)
	}

	shared := &Config{CWD: repoRoot, Git: &MockGitRunner{}}
	var wg sync.WaitGroup
	for range 8 {
		wg.Add(1)
		go func() {
			defer wg.Done()
			cmd := &cobra.Command{}
			cmd.SetErr(&bytes.Buffer{})
			SetConfig(cmd, shared)
			_ = shared.GitClient()
			if pcfg, loadErr := shared.LoadProjectConfig(t.Context()); loadErr != nil || pcfg.Gerrit.Project != "from-disk" {
				t.Errorf("concurrent LoadProjectConfig = (%+v, %v)", pcfg, loadErr)
			}
		}()
	}
	wg.Wait()
}

func TestRootGhishTOML_Valid(t *testing.T) {
	rootTOMLPath := filepath.Join("..", ".ghish.toml")
	data, err := os.ReadFile(rootTOMLPath)
	if err != nil {
		t.Fatalf("os.ReadFile(%q): %v", rootTOMLPath, err)
	}
	dst := DefaultProjectConfig()
	if err := applyTOMLFile(rootTOMLPath, string(data), scopeRepo, dst); err != nil {
		t.Fatalf("root .ghish.toml applyTOMLFile failed: %v", err)
	}
	if err := dst.Validate(); err != nil {
		t.Fatalf("root .ghish.toml Validate failed: %v", err)
	}
	if len(dst.Warnings) != 0 {
		t.Errorf("root .ghish.toml warnings = %v, want none", dst.Warnings)
	}
}
