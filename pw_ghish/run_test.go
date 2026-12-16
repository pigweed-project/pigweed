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
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"slices"
	"strings"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"github.com/spf13/cobra"
)

func TestRunList(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Test Run List"))
	server.OnSearchBuilds(
		FakeBuild("111", "builder-pass", "SUCCESS", WithTimes("2026-09-08T10:00:00Z", "2026-09-08T10:02:00Z")),
		FakeBuild("222", "builder-fail", "FAILURE", WithTimes("2026-09-08T10:00:00Z", "2026-09-08T10:01:00Z")),
	)

	output, err := executeCommand(RootCmd, "run", "list", "12345")
	if err != nil {
		t.Fatalf("run list failed: %v\nOutput: %s", err, output)
	}

	if !strings.Contains(output, "builder-pass") || !strings.Contains(output, "builder-fail") {
		t.Errorf("Expected both builders in run list output, got:\n%s", output)
	}
	if !strings.Contains(output, "111") || !strings.Contains(output, "222") {
		t.Errorf("Expected build IDs in output, got:\n%s", output)
	}
	if !strings.Contains(output, "Showing 2 checks for Change 12345 (Patchset 1) • Test Run List") {
		t.Errorf("Expected context header in run list output, got:\n%s", output)
	}
}

func TestRunView_DefaultStructuredSummary(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Test Run View Summary"))
	server.OnSearchBuilds(
		FakeBuild("111", "builder-pass", "SUCCESS", WithTimes("2026-09-08T10:00:00Z", "2026-09-08T10:02:00Z")),
		FakeBuild("222", "builder-fail", "FAILURE", WithTimes("2026-09-08T10:00:00Z", "2026-09-08T10:01:00Z")),
	)

	output, err := executeCommand(RootCmd, "run", "view", "12345")
	if err != nil {
		t.Fatalf("run view failed: %v\nOutput: %s", err, output)
	}

	if !strings.Contains(output, "Change 12345 (Patchset 1)") {
		t.Errorf("Expected Change 12345 (Patchset 1) in run view output, got:\n%s", output)
	}
	if !strings.Contains(output, "Test Run View Summary") {
		t.Errorf("Expected subject in run view output, got:\n%s", output)
	}
	if !strings.Contains(output, "JOBS") {
		t.Errorf("Expected JOBS section header, got:\n%s", output)
	}
	if !strings.Contains(output, "builder-pass") || !strings.Contains(output, "builder-fail") {
		t.Errorf("Expected builders in JOBS list, got:\n%s", output)
	}
	if !strings.Contains(output, "To view failed logs:   gh run view 12345 --log-failed") {
		t.Errorf("Expected helpful footer hints, got:\n%s", output)
	}
}

func TestRunView_Default_JSON(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Test Run View Summary JSON"))
	server.OnSearchBuilds(
		FakeBuild("111", "builder-pass", "SUCCESS"),
	)

	output, err := executeCommand(RootCmd, "run", "view", "12345", "--json")
	if err != nil {
		t.Fatalf("run view --json failed: %v\nOutput: %s", err, output)
	}

	var parsed map[string]any
	if err := json.Unmarshal([]byte(output), &parsed); err != nil {
		t.Fatalf("Failed to parse JSON: %v\nOutput: %s", err, output)
	}
	if parsed["subject"] != "Test Run View Summary JSON" {
		t.Errorf("Expected subject in JSON, got %v", parsed["subject"])
	}
	if parsed["status"] != "SUCCESS" {
		t.Errorf("Expected status SUCCESS in JSON, got %v", parsed["status"])
	}
	jobs, ok := parsed["jobs"].([]any)
	if !ok || len(jobs) != 1 {
		t.Errorf("Expected 1 job in JSON, got %v", parsed["jobs"])
	}
}

func TestRunView_LogFailed(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Test Run View Log Failed"))
	server.OnSearchBuilds(
		FakeBuild("222", "pigweed-lint", "FAILURE"),
	)
	server.OnGetBuild(FakeBuildDetails("222", "pigweed-lint", "FAILURE",
		WithBuildSummary("flake in linter"),
		WithSteps(FakeStep("lint_check", "FAILURE")),
	))

	output, err := executeCommand(RootCmd, "run", "view", "12345", "--log-failed")
	if err != nil {
		t.Fatalf("run view --log-failed failed: %v\nOutput: %s", err, output)
	}

	if !strings.Contains(output, "FAILURE: pigweed-lint (Build 222)") {
		t.Errorf("Expected failure report for pigweed-lint, got:\n%s", output)
	}
	if !strings.Contains(output, "flake in linter") {
		t.Errorf("Expected failure summary markdown in output, got:\n%s", output)
	}
}

func TestRunView_LogFailed_NoFailedChecks(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("All Passing Change"))
	server.OnSearchBuilds(
		FakeBuild("111", "pigweed-build", "SUCCESS"),
	)

	output, err := executeCommand(RootCmd, "run", "view", "12345", "--log-failed")
	if err != nil {
		t.Fatalf("run view --log-failed failed: %v\nOutput: %s", err, output)
	}

	if !strings.Contains(output, "No failed checks found on this change.") {
		t.Errorf("Expected 'No failed checks found on this change.', got:\n%s", output)
	}
}

func TestRunView_VerboseSteps(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Steps Change"))
	server.OnSearchBuilds(
		FakeBuild("111", "pigweed-compile", "STARTED"),
	)
	server.OnGetBuild(FakeBuildDetails("111", "pigweed-compile", "STARTED",
		WithSteps(
			FakeStep("setup", "SUCCESS"),
			FakeStep("compile", "STARTED"),
		),
	))

	output, err := executeCommand(RootCmd, "run", "view", "12345", "pigweed-compile", "-v")
	if err != nil {
		t.Fatalf("run view -v failed: %v\nOutput: %s", err, output)
	}

	if !strings.Contains(output, "Steps for pigweed-compile (Build 111)") {
		t.Errorf("Expected steps header, got:\n%s", output)
	}
	if !strings.Contains(output, "✓  setup") || !strings.Contains(output, "●  compile") {
		t.Errorf("Expected step items, got:\n%s", output)
	}

	runOut, err := executeCommand(RootCmd, "run", "view", "12345", "-j", "pigweed-compile", "--log-failed")
	if err != nil || !strings.Contains(runOut, "gh run view 12345 -j pigweed-compile -v") {
		t.Errorf("run view -j --log-failed on running build = (%q, %v), want 'gh run view 12345 -j pigweed-compile -v'", runOut, err)
	}
}

func TestRunView_JobFlag(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Job Flag Change"))
	server.OnSearchBuilds(
		FakeBuild("111", "pigweed-compile", "FAILURE"),
	)
	server.OnGetBuild(FakeBuildDetails("111", "pigweed-compile", "FAILURE",
		WithBuildSummary("compiler error"),
	))

	output, err := executeCommand(RootCmd, "run", "view", "12345", "-j", "pigweed-compile", "--log-failed")
	if err != nil {
		t.Fatalf("run view -j failed: %v\nOutput: %s", err, output)
	}

	if !strings.Contains(output, "FAILURE: pigweed-compile (Build 111)") {
		t.Errorf("Expected failure report for pigweed-compile, got:\n%s", output)
	}
}

func TestRunView_JobFlag_ShowsStepsByDefault(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Job Flag Steps Default"))
	server.OnSearchBuilds(
		FakeBuild("111", "pigweed-compile", "SUCCESS"),
	)
	server.OnGetBuild(FakeBuildDetails("111", "pigweed-compile", "SUCCESS",
		WithSteps(
			FakeStep("setup", "SUCCESS"),
			FakeStep("build", "SUCCESS"),
		),
	))

	output, err := executeCommand(RootCmd, "run", "view", "12345", "-j", "pigweed-compile")
	if err != nil {
		t.Fatalf("run view -j failed: %v\nOutput: %s", err, output)
	}

	if !strings.Contains(output, "Steps for pigweed-compile (Build 111)") {
		t.Errorf("Expected steps header by default when targeting builder, got:\n%s", output)
	}
	if !strings.Contains(output, "✓  setup") || !strings.Contains(output, "✓  build") {
		t.Errorf("Expected steps in output, got:\n%s", output)
	}
}

func TestRunView_Web(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Web Run View"))
	server.OnSearchBuilds(
		FakeBuild("8671017385591991697", "static-checks-pigweed", "SUCCESS"),
	)

	var openedURL string
	oldOpenBrowser := OpenBrowserFn
	defer func() { OpenBrowserFn = oldOpenBrowser }()
	OpenBrowserFn = func(urlStr string) error {
		openedURL = urlStr
		return nil
	}

	output, err := executeCommand(RootCmd, "run", "view", "12345", "static-checks-pigweed", "-w")
	if err != nil {
		t.Fatalf("run view -w failed: %v\nOutput: %s", err, output)
	}

	if openedURL != "https://ci.chromium.org/b/8671017385591991697" {
		t.Errorf("Expected browser to open Buildbucket URL https://ci.chromium.org/b/8671017385591991697, got %q", openedURL)
	}
	if !strings.Contains(output, "Opening https://ci.chromium.org/b/8671017385591991697 in your browser.") {
		t.Errorf("Expected 'Opening ... in your browser.' in output, got:\n%s", output)
	}
}

func TestRunRerun_Failed(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Rerun Change"))
	server.OnSearchBuilds(
		FakeBuild("111", "pigweed-linux", "FAILURE", WithBucket("pigweed.try")),
	)

	output, err := executeCommand(RootCmd, "run", "rerun", "12345", "--failed", "--dry-run")
	if err != nil {
		t.Fatalf("run rerun --failed failed: %v\nOutput: %s", err, output)
	}

	if !strings.Contains(output, "[dry-run]") || !strings.Contains(output, "pigweed-linux") {
		t.Errorf("Expected dry-run rerun for pigweed-linux, got:\n%s", output)
	}
}

func TestRunRerun_Job(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Rerun Job Change"))
	server.OnSearchBuilds(
		FakeBuild("111", "pigweed-linux", "FAILURE", WithBucket("pigweed.try")),
	)

	output, err := executeCommand(RootCmd, "run", "rerun", "12345", "-j", "pigweed-linux", "--dry-run")
	if err != nil {
		t.Fatalf("run rerun -j failed: %v\nOutput: %s", err, output)
	}

	if !strings.Contains(output, "[dry-run]") || !strings.Contains(output, "pigweed-linux") {
		t.Errorf("Expected dry-run rerun for pigweed-linux, got:\n%s", output)
	}
}

func TestRunRerun_MissingBuilderError(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Rerun Missing Error Change"))
	server.OnSearchBuilds(
		FakeBuild("111", "pigweed-linux", "FAILURE", WithBucket("pigweed.try")),
	)

	_, err := executeCommand(RootCmd, "run", "rerun", "12345")
	if err == nil {
		t.Fatal("Expected error when no builder specified and --failed not passed, got nil")
	}
	errStr := err.Error()
	if !strings.Contains(errStr, "specify a builder name or pass --failed") {
		t.Errorf("Expected guidance to specify builder name or --failed, got: %v", err)
	}
	if !strings.Contains(errStr, "pigweed-linux") {
		t.Errorf("Expected failed builder to be listed, got: %v", err)
	}
	if !strings.Contains(errStr, "gh run rerun 12345 --failed") {
		t.Errorf("Expected change-scoped usage example, got: %v", err)
	}
}

func TestRunView_DirectBuildID(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnGetBuild(FakeBuildDetails("8671182706745774001", "pigweed-lint", "FAILURE",
		WithBuildSummary("lint check failed"),
	))

	output, err := executeCommand(RootCmd, "run", "view", "8671182706745774001", "-v")
	if err != nil {
		t.Fatalf("run view direct build ID failed: %v\nOutput: %s", err, output)
	}

	if !strings.Contains(output, "Steps for pigweed-lint (Build 8671182706745774001)") {
		t.Errorf("Expected steps tree for direct build ID, got:\n%s", output)
	}
}

func TestRunView_DirectBuildID_Web(t *testing.T) {
	var openedURL string
	origOpen := OpenBrowserFn
	defer func() { OpenBrowserFn = origOpen }()
	OpenBrowserFn = func(url string) error {
		openedURL = url
		return nil
	}

	output, err := executeCommand(RootCmd, "run", "view", "8671182706745774001", "-w")
	if err != nil {
		t.Fatalf("run view -w failed: %v\nOutput: %s", err, output)
	}

	if !strings.Contains(output, "Opening https://ci.chromium.org/b/8671182706745774001 in your browser.") {
		t.Errorf("Expected opening message, got:\n%s", output)
	}
	if openedURL != "https://ci.chromium.org/b/8671182706745774001" {
		t.Errorf("Expected URL https://ci.chromium.org/b/8671182706745774001, got %q", openedURL)
	}
}

func TestRunView_BuilderNotFound_ShowsAvailable(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Builder Not Found Change"))
	server.OnSearchBuilds(
		FakeBuild("111", "pigweed-linux", "SUCCESS"),
	)

	_, err := executeCommand(RootCmd, "run", "view", "12345", "-v", "-j", "nonexistent")
	if err == nil {
		t.Fatal("Expected error for nonexistent builder, got nil")
	}
	errStr := err.Error()
	if !strings.Contains(errStr, "check \"nonexistent\" not found") {
		t.Errorf("Expected not found message, got: %v", err)
	}
	if !strings.Contains(errStr, "pigweed-linux") {
		t.Errorf("Expected available check pigweed-linux to be listed, got: %v", err)
	}
	if _, err := executeCommand(RootCmd, "run", "view", "12345", "--log-failed", "-j", "nonexistent"); err == nil || !strings.Contains(err.Error(), "Run 'gh run list 12345' to view all checks") {
		t.Errorf("Expected 'gh run list 12345' hint in --log-failed error, got: %v", err)
	}
	emptyServer := NewMockGerritServer(t)
	emptyServer.OnDefaultChange(12345, WithSubject("Builder Not Found Change"))
	emptyServer.OnSearchBuilds()
	if _, err := executeCommand(RootCmd, "run", "view", "12345", "--log-failed", "-j", "nonexistent"); err == nil || !strings.Contains(err.Error(), "Run 'gh run list 12345' to view check status") {
		t.Errorf("Expected 'gh run list 12345' no-checks hint in --log-failed error, got: %v", err)
	}
}

func TestRunRerun_BuilderNotFound_ShowsAvailable(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Rerun Not Found Change"))
	server.OnSearchBuilds(
		FakeBuild("111", "pigweed-linux", "SUCCESS"),
	)

	_, err := executeCommand(RootCmd, "run", "rerun", "12345", "-j", "nonexistent")
	if err == nil {
		t.Fatal("Expected error for nonexistent builder, got nil")
	}
	errStr := err.Error()
	if !strings.Contains(errStr, "builder \"nonexistent\" not found") {
		t.Errorf("Expected not found message, got: %v", err)
	}
	if !strings.Contains(errStr, "pigweed-linux") {
		t.Errorf("Expected available check pigweed-linux to be listed, got: %v", err)
	}
}

func TestRunList_JSON(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Run List JSON"))
	server.OnSearchBuilds(
		FakeBuild("111", "pigweed-linux", "SUCCESS"),
	)

	output, err := executeCommand(RootCmd, "run", "list", "12345", "--json")
	if err != nil {
		t.Fatalf("run list --json failed: %v\nOutput: %s", err, output)
	}

	var parsed []map[string]any
	if err := json.Unmarshal([]byte(output), &parsed); err != nil {
		t.Fatalf("Failed to parse JSON output: %v\nOutput: %s", err, output)
	}
	if len(parsed) != 1 {
		t.Fatalf("Expected 1 build in JSON output, got %d", len(parsed))
	}
	if parsed[0]["name"] != "pigweed-linux" {
		t.Errorf("Expected builder pigweed-linux, got %v", parsed[0]["name"])
	}
}

func TestParseRunTargetArgs(t *testing.T) {
	ctx := context.Background()
	mockGit := NewMockGit(t).WithCommit("Subject\n\nChange-Id: I9999999999999999999999999999999999999999\n")
	cmd := mockCmdWithGit(ctx, mockGit)

	t.Run("zero args uses active change and jobFlag", func(t *testing.T) {
		rawID, builder, directID, err := parseRunTargetArgs(cmd, nil, "pigweed-linux", true)
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if rawID != "I9999999999999999999999999999999999999999" || builder != "pigweed-linux" || directID != "" {
			t.Errorf("got (%q, %q, %q)", rawID, builder, directID)
		}
	})

	t.Run("one arg Buildbucket ID when allowBuildID is true", func(t *testing.T) {
		rawID, builder, directID, err := parseRunTargetArgs(cmd, []string{"8680709829694997521"}, "", true)
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if rawID != "" || builder != "" || directID != "8680709829694997521" {
			t.Errorf("got (%q, %q, %q)", rawID, builder, directID)
		}
	})

	t.Run("one arg numeric change number", func(t *testing.T) {
		rawID, builder, directID, err := parseRunTargetArgs(cmd, []string{"12345"}, "my-job", false)
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if rawID != "12345" || builder != "my-job" || directID != "" {
			t.Errorf("got (%q, %q, %q)", rawID, builder, directID)
		}
	})

	t.Run("one arg builder name resolves active change", func(t *testing.T) {
		rawID, builder, directID, err := parseRunTargetArgs(cmd, []string{"pigweed-windows"}, "", false)
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if rawID != "I9999999999999999999999999999999999999999" || builder != "pigweed-windows" || directID != "" {
			t.Errorf("got (%q, %q, %q)", rawID, builder, directID)
		}
	})

	t.Run("one arg custom shortlink loads config", func(t *testing.T) {
		repoDir := t.TempDir()
		_ = os.Mkdir(filepath.Join(repoDir, ".git"), 0o755)
		_ = os.WriteFile(filepath.Join(repoDir, ".ghish.toml"), []byte("[gerrit.shortlinks]\n\"acmer\" = \"acme-review.googlesource.com\"\n"), 0o644)
		t.Cleanup(func() { SetCustomShortlinks(nil) })

		cfgCmd := &cobra.Command{}
		cfgCmd.SetContext(ctx)
		SetConfig(cfgCmd, &Config{Git: mockGit, CWD: repoDir})
		if rawID, builder, _, err := parseRunTargetArgs(cfgCmd, []string{"acmer/12345"}, "", false); err != nil || rawID != "acmer/12345" || builder != "" {
			t.Errorf("got (%q, %q, %v), want (acmer/12345, \"\", nil)", rawID, builder, err)
		}
	})

	t.Run("one arg with jobFlag resolves arg as change", func(t *testing.T) {
		branchGit := NewMockGit(t).
			WithCommit("Local HEAD\n\nChange-Id: I1111111111111111111111111111111111111111\n").
			OnCommand("config --get branch.other.gerrit-change-id", "I2222222222222222222222222222222222222222\n").
			OnError("rev-parse --verify", errors.New("not a ref")).
			OnError("show-ref", errors.New("not a ref"))
		branchCmd := mockCmdWithGit(ctx, branchGit)
		for _, tc := range []struct{ arg, want string }{
			{"other", "I2222222222222222222222222222222222222222"},
			{"unknown/12345", "unknown/12345"},
		} {
			if rawID, builder, _, err := parseRunTargetArgs(branchCmd, []string{tc.arg}, "my-job", false); err != nil || rawID != tc.want || builder != "my-job" {
				t.Errorf("%s: got (%q, %q, %v), want (%q, my-job, nil)", tc.arg, rawID, builder, err, tc.want)
			}
		}
	})

	t.Run("two args change and builder", func(t *testing.T) {
		rawID, builder, directID, err := parseRunTargetArgs(cmd, []string{"12345", "pos-builder"}, "flag-builder", true)
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if rawID != "12345" || builder != "flag-builder" || directID != "" {
			t.Errorf("got (%q, %q, %q)", rawID, builder, directID)
		}
	})
}

func TestCollectFailedBuilders(t *testing.T) {
	builds := []bbBuild{
		FakeBuild("1", "builder-pass", "SUCCESS"),
		FakeBuild("2", "builder-fail", "FAILURE"),
		FakeBuild("3", "builder-infra", "INFRA_FAILURE"),
		FakeBuild("4", "builder-exp-fail", "FAILURE", WithExperiments("luci.non_production")),
		FakeBuild("5", "builder-fail", "FAILURE"), // duplicate builder name
	}

	gotNoExp := collectFailedBuilders(builds, false)
	if len(gotNoExp) != 2 || gotNoExp[0] != "builder-fail" || gotNoExp[1] != "builder-infra" {
		t.Errorf("collectFailedBuilders(includeExperimental=false) = %v, want [builder-fail builder-infra]", gotNoExp)
	}

	gotExp := collectFailedBuilders(builds, true)
	if len(gotExp) != 3 || gotExp[2] != "builder-exp-fail" {
		t.Errorf("collectFailedBuilders(includeExperimental=true) = %v, want 3 items including builder-exp-fail", gotExp)
	}
}

func TestRunView_JobFlag_LogFailed_IgnoresSupersededFailure(t *testing.T) {
	// Patchset 9 is a commit-message-only change of patchset 8, so builds from
	// both are valid for patchset 9.
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345,
		WithSubject("Superseded failure"),
		WithPatchsetKind(8, "REWORK"),
		WithPatchsetKind(9, "NO_CODE_CHANGE"),
	)
	server.OnSearchBuildsByPatchset(map[int][]bbBuild{
		9: {FakeBuild("901", "static-checks-pigweed", "SUCCESS")},
		8: {FakeBuild("802", "static-checks-pigweed", "FAILURE")},
	})
	server.OnGetBuild(FakeBuildDetails("901", "static-checks-pigweed", "SUCCESS"))

	output, err := executeCommand(RootCmd, "run", "view", "12345", "-j", "static-checks-pigweed", "--log-failed")
	if err != nil {
		t.Fatalf("run view -j --log-failed failed: %v\nOutput: %s", err, output)
	}

	if containsBuildID(output, "802") {
		t.Errorf("reported superseded patchset 8 failure (build 802), got:\n%s", output)
	}
	if !containsBuildID(output, "901") {
		t.Errorf("expected newest build 901 from patchset 9, got:\n%s", output)
	}
}

// newReusedBuildServer serves Change 12345 where patchset 9 is a
// commit-message-only change of patchset 8. static-checks-pigweed ran on
// patchset 9 (build 901, SUCCESS) and pigweed-linux only ran on patchset 8
// (build 801, FAILURE), so build 801 is reused for patchset 9.
func newReusedBuildServer(t *testing.T) *MockGerritServer {
	t.Helper()
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345,
		WithSubject("Reused build"),
		WithPatchsetKind(8, "REWORK"),
		WithPatchsetKind(9, "NO_CODE_CHANGE"),
	)
	server.OnSearchBuildsByPatchset(map[int][]bbBuild{
		9: {FakeBuild("901", "static-checks-pigweed", "SUCCESS")},
		8: {FakeBuild("801", "pigweed-linux", "FAILURE")},
	})
	return server
}

// containsBuildID reports whether s mentions the build ID id as a whole
// number. A plain substring match is flaky because mock-server URLs embed
// random ports (e.g. 127.0.0.1:41801 contains "801").
func containsBuildID(s, id string) bool {
	return regexp.MustCompile(`\b` + regexp.QuoteMeta(id) + `\b`).MatchString(s)
}

// checkReusedBuildNotes verifies that the line mentioning build 801 is labeled
// with patchset 8 and the line mentioning build 901 carries no label.
func checkReusedBuildNotes(t *testing.T, output string) {
	t.Helper()
	var saw801, saw901 bool
	for _, line := range strings.Split(output, "\n") {
		if containsBuildID(line, "801") {
			saw801 = true
			if !strings.Contains(line, "(from patchset 8)") {
				t.Errorf("expected build 801 line to contain %q, got: %q", "(from patchset 8)", line)
			}
		}
		if containsBuildID(line, "901") {
			saw901 = true
			if strings.Contains(line, "from patchset") {
				t.Errorf("build 901 ran on the current patchset and should not be labeled, got: %q", line)
			}
		}
	}
	if !saw801 || !saw901 {
		t.Errorf("expected both builds 801 and 901 in output, got:\n%s", output)
	}
}

func TestRunList_LabelsReusedBuilds(t *testing.T) {
	newReusedBuildServer(t)
	output, err := executeCommand(RootCmd, "run", "list", "12345")
	if err != nil {
		t.Fatalf("run list failed: %v\nOutput: %s", err, output)
	}
	checkReusedBuildNotes(t, output)
}

func TestRunView_Summary_LabelsReusedBuilds(t *testing.T) {
	newReusedBuildServer(t)
	output, err := executeCommand(RootCmd, "run", "view", "12345")
	if err != nil {
		t.Fatalf("run view failed: %v\nOutput: %s", err, output)
	}
	checkReusedBuildNotes(t, output)
}

func TestRunView_LogFailed_LabelsReusedBuild(t *testing.T) {
	server := newReusedBuildServer(t)
	server.OnGetBuild(FakeBuildDetails("801", "pigweed-linux", "FAILURE"))

	output, err := executeCommand(RootCmd, "run", "view", "12345", "--log-failed")
	if err != nil {
		t.Fatalf("run view --log-failed failed: %v\nOutput: %s", err, output)
	}
	if want := "FAILURE: pigweed-linux (Build 801, from patchset 8)"; !strings.Contains(output, want) {
		t.Errorf("expected failure header %q, got:\n%s", want, output)
	}
}

// newCanceledOverSuccessServer serves Change 12345 where patchset 10 is a
// trivial rebase of patchset 9:
//   - pigweed-linux passed on patchset 9 (901) and was canceled on 10 (1001).
//   - static-checks-pigweed failed on patchset 9 (902) and passed on 10 (1002).
//
// pr checks reports builds 901 and 1002.
func newCanceledOverSuccessServer(t *testing.T) *MockGerritServer {
	t.Helper()
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345,
		WithSubject("Canceled over success"),
		WithPatchsetKind(9, "REWORK"),
		WithPatchsetKind(10, "TRIVIAL_REBASE"),
	)
	server.OnSearchBuildsByPatchset(map[int][]bbBuild{
		10: {
			FakeBuild("1001", "pigweed-linux", "CANCELED"),
			FakeBuild("1002", "static-checks-pigweed", "SUCCESS"),
		},
		9: {
			FakeBuild("901", "pigweed-linux", "SUCCESS"),
			FakeBuild("902", "static-checks-pigweed", "FAILURE"),
		},
	})
	server.OnGetBuild(map[string]*LUCIBuildDetails{
		"901":  FakeBuildDetails("901", "pigweed-linux", "SUCCESS"),
		"1002": FakeBuildDetails("1002", "static-checks-pigweed", "SUCCESS"),
	})
	return server
}

func fetchedGetBuildIDs(t *testing.T, server *MockGerritServer) []string {
	t.Helper()
	var ids []string
	for _, r := range server.Requests() {
		if r.Path == "/prpc/buildbucket.v2.Builds/GetBuild" {
			ids = append(ids, DecodeRequest[bbGetBuildRequest](t, &r).ID)
		}
	}
	return ids
}

func TestRunView_JobFlag_StepTree_PrefersOlderSuccessOverCancel(t *testing.T) {
	server := newCanceledOverSuccessServer(t)
	output, err := executeCommand(RootCmd, "run", "view", "12345", "-j", "pigweed-linux")
	if err != nil {
		t.Fatalf("run view -j failed: %v\nOutput: %s", err, output)
	}
	if fetched := fetchedGetBuildIDs(t, server); fmt.Sprint(fetched) != "[901]" {
		t.Errorf("fetched builds %v, want [901] (the success pr checks reports, not canceled 1001)", fetched)
	}
}

func TestRunView_Web_JobFlag_PrefersOlderSuccessOverCancel(t *testing.T) {
	newCanceledOverSuccessServer(t)
	var opened string
	origOpen := OpenBrowserFn
	defer func() { OpenBrowserFn = origOpen }()
	OpenBrowserFn = func(urlStr string) error {
		opened = urlStr
		return nil
	}

	output, err := executeCommand(RootCmd, "run", "view", "12345", "-j", "pigweed-linux", "-w")
	if err != nil {
		t.Fatalf("run view -j -w failed: %v\nOutput: %s", err, output)
	}
	if want := "https://ci.chromium.org/b/901"; opened != want {
		t.Errorf("opened %q, want %q", opened, want)
	}
}

func TestRunView_Verbose_IgnoresSupersededFailure(t *testing.T) {
	server := newCanceledOverSuccessServer(t)
	output, err := executeCommand(RootCmd, "run", "view", "12345", "-v")
	if err != nil {
		t.Fatalf("run view -v failed: %v\nOutput: %s", err, output)
	}
	if fetched := fetchedGetBuildIDs(t, server); len(fetched) != 1 || fetched[0] == "902" || fetched[0] == "1001" {
		t.Errorf("fetched builds %v; want one build that pr checks reports (901 or 1002), not superseded 902 or canceled 1001", fetched)
	}
}

func TestRunRerun_UsesActualBuildProjectAndBucket(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345,
		WithSubject("Generic Host Rerun"),
		WithProjectName("bar/baz"),
	)
	server.OnSearchBuilds(
		FakeBuild("777", "bar-bazel-test", "FAILURE",
			WithBuildProject("foo-ci"),
			WithBucket("try"),
		),
	)

	// Rerun --failed on a host without configured buildbucket_project.
	outFailed, err := executeCommand(RootCmd, "run", "rerun", "https://acme-review.googlesource.com/c/bar/baz/+/12345/1", "--failed", "--dry-run")
	if err != nil {
		t.Fatalf("run rerun --failed failed: %v\nOutput: %s", err, outFailed)
	}
	wantCmd := "bb add -cl https://acme-review.googlesource.com/c/bar/baz/+/12345/1 foo-ci/try/bar-bazel-test"
	if !strings.Contains(outFailed, wantCmd) {
		t.Errorf("Expected dry-run output to contain %q, got:\n%s", wantCmd, outFailed)
	}

	// Rerun with fully qualified -j <project>/<bucket>/<builder>.
	outQual, err := executeCommand(RootCmd, "run", "rerun", "https://acme-review.googlesource.com/c/bar/baz/+/12345/1", "-j", "foo-ci/try/bar-bazel-test", "--dry-run")
	if err != nil {
		t.Fatalf("run rerun -j foo-ci/try/bar-bazel-test failed: %v\nOutput: %s", err, outQual)
	}
	if !strings.Contains(outQual, wantCmd) {
		t.Errorf("Expected dry-run output to contain %q, got:\n%s", wantCmd, outQual)
	}

	// Rerun with two-part -j <bucket>/<builder>, matching against existing builds to resolve the project.
	outBucketBuilder, err := executeCommand(RootCmd, "run", "rerun", "https://acme-review.googlesource.com/c/bar/baz/+/12345/1", "-j", "try/bar-bazel-test", "--dry-run")
	if err != nil {
		t.Fatalf("run rerun -j try/bar-bazel-test failed: %v\nOutput: %s", err, outBucketBuilder)
	}
	if !strings.Contains(outBucketBuilder, wantCmd) {
		t.Errorf("Expected dry-run output to contain %q, got:\n%s", wantCmd, outBucketBuilder)
	}
}

func TestRunList_HideTagFiltersFromProjectConfig(t *testing.T) {
	tmpDir := t.TempDir()
	toml := `
[ci]
hide_tag_filters = ["hide-in-gerrit:subbuild"]
`
	if err := os.WriteFile(filepath.Join(tmpDir, ".ghish.toml"), []byte(toml), 0644); err != nil {
		t.Fatalf("failed to write .ghish.toml: %v", err)
	}

	server := NewMockGerritServer(t)
	MockCWD = tmpDir
	server.OnDefaultChange(12345, WithSubject("Run List Hide Subbuilds"))
	server.OnSearchBuilds(
		FakeBuild("100", "fuchsia-x64-orchestrator", "SUCCESS"),
		FakeBuild("101", "core.x64-subbuild", "SUCCESS", WithTags(bbTag{Key: "hide-in-gerrit", Value: "subbuild"})),
	)

	output, err := executeCommand(RootCmd, "run", "list", "12345")
	if err != nil {
		t.Fatalf("run list failed: %v\nOutput: %s", err, output)
	}
	if !strings.Contains(output, "fuchsia-x64-orchestrator") {
		t.Errorf("Expected orchestrator in output, got:\n%s", output)
	}
	if strings.Contains(output, "core.x64-subbuild") {
		t.Errorf("Expected subbuild to be hidden by hide_tag_filters, got:\n%s", output)
	}
	if !strings.Contains(output, "1") || !strings.Contains(output, "hidden") {
		t.Errorf("Expected hidden count note in output, got:\n%s", output)
	}
}

func TestRunRerun_Failed_SkipsSubbuildsWithSkipRetryTag(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Rerun Skip Subbuild"))
	server.OnSearchBuilds(
		FakeBuild("100", "fuchsia-x64-orchestrator", "FAILURE", WithBuildProject("fuchsia"), WithBucket("try")),
		FakeBuild("101", "core.x64-subbuild", "FAILURE",
			WithBuildProject("fuchsia"),
			WithBucket("ci"),
			WithTags(bbTag{Key: "skip-retry-in-gerrit", Value: "subbuild"}),
		),
	)

	output, err := executeCommand(RootCmd, "run", "rerun", "12345", "--failed", "--dry-run")
	if err != nil {
		t.Fatalf("run rerun --failed failed: %v\nOutput: %s", err, output)
	}
	if !strings.Contains(output, "fuchsia-x64-orchestrator") {
		t.Errorf("Expected parent orchestrator to be scheduled for rerun, got:\n%s", output)
	}
	if strings.Contains(output, "core.x64-subbuild") {
		t.Errorf("Expected child subbuild with skip-retry-in-gerrit:subbuild tag to be skipped, got:\n%s", output)
	}
}

func TestRunView_LogFailed_ParallelAndDeterministicOrder(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Parallel Failure Reports"))
	server.OnSearchBuilds(
		FakeBuild("101", "builder-alpha", "FAILURE"),
		FakeBuild("102", "builder-beta", "FAILURE"),
		FakeBuild("103", "builder-gamma", "INFRA_FAILURE"),
		FakeBuild("104", "builder-delta", "FAILURE"),
	)

	var inFlight atomic.Int32
	allArrived := make(chan struct{})
	var allOnce sync.Once

	detailsByID := map[string]*LUCIBuildDetails{
		"101": FakeBuildDetails("101", "builder-alpha", "FAILURE", WithBuildSummary("alpha failure")),
		"102": FakeBuildDetails("102", "builder-beta", "FAILURE", WithBuildSummary("beta failure")),
		"103": FakeBuildDetails("103", "builder-gamma", "INFRA_FAILURE", WithBuildSummary("gamma failure")),
		"104": FakeBuildDetails("104", "builder-delta", "FAILURE", WithBuildSummary("delta failure")),
	}

	server.On("POST", "/prpc/buildbucket.v2.Builds/GetBuild", func(w http.ResponseWriter, r *http.Request) {
		bodyBytes, _ := io.ReadAll(r.Body)
		var req struct {
			ID string `json:"id"`
		}
		_ = json.Unmarshal(bodyBytes, &req)

		if inFlight.Add(1) == 4 {
			allOnce.Do(func() { close(allArrived) })
		}
		timeout := time.NewTimer(2 * time.Second)
		defer timeout.Stop()
		select {
		case <-allArrived:
		case <-timeout.C:
			t.Errorf("expected all 4 GetBuild RPCs to run in parallel, only %d arrived concurrently", inFlight.Load())
		}
		server.RespondJSON(w, http.StatusOK, detailsByID[req.ID])
	})

	output, err := executeCommand(RootCmd, "run", "view", "12345", "--log-failed", "--json")
	if err != nil {
		t.Fatalf("run view --log-failed --json failed: %v\nOutput: %s", err, output)
	}

	var reports []FailureReport
	if err := json.Unmarshal([]byte(output), &reports); err != nil {
		t.Fatalf("failed to parse JSON reports: %v\nOutput: %s", err, output)
	}
	if len(reports) != 4 {
		t.Fatalf("expected 4 failure reports, got %d", len(reports))
	}
	wantBuilders := []string{"builder-alpha", "builder-beta", "builder-gamma", "builder-delta"}
	for i, want := range wantBuilders {
		if reports[i].Builder != want {
			t.Errorf("reports[%d].Builder = %q, want %q (deterministic order violated)", i, reports[i].Builder, want)
		}
	}
}

func TestRunView_Summary_CollapsesPassingChecksAndExpandsWithAll(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Run View Collapse Passing"))
	server.OnSearchBuilds(fakeTenPassOneFailBuilds()...)

	output, err := executeCommand(RootCmd, "run", "view", "12345")
	if err != nil {
		t.Fatalf("run view failed: %v\nOutput: %s", err, output)
	}
	if !strings.Contains(output, "fail-builder") {
		t.Errorf("Expected fail-builder in output, got:\n%s", output)
	}
	wantOmitted := "10 passing checks omitted (use --all to list)"
	if !strings.Contains(output, wantOmitted) {
		t.Errorf("Expected %q in output, got:\n%s", wantOmitted, output)
	}
	if strings.Contains(output, "pass-builder-01") {
		t.Errorf("Expected individual passing checks to be collapsed in default run view, got:\n%s", output)
	}

	allOutput, err := executeCommand(RootCmd, "run", "view", "12345", "--all")
	if err != nil {
		t.Fatalf("run view --all failed: %v\nOutput: %s", err, allOutput)
	}
	for i := 1; i <= 10; i++ {
		name := fmt.Sprintf("pass-builder-%02d", i)
		if !strings.Contains(allOutput, name) {
			t.Errorf("Expected %q in --all output, got:\n%s", name, allOutput)
		}
	}
	if strings.Contains(allOutput, "passing checks omitted") {
		t.Errorf("Expected no omitted passing line with --all, got:\n%s", allOutput)
	}
}

func TestRunView_Summary_AllGreenOmitsLogFailedFooter(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("All Green Run View"))
	server.OnSearchBuilds(
		FakeBuild("101", "builder-pass-1", "SUCCESS"),
		FakeBuild("102", "builder-pass-2", "SUCCESS"),
	)

	output, err := executeCommand(RootCmd, "run", "view", "12345")
	if err != nil {
		t.Fatalf("run view failed: %v\nOutput: %s", err, output)
	}
	if strings.Contains(output, "To view failed logs:") {
		t.Errorf("Expected 'To view failed logs:' footer to be omitted when all checks pass, got:\n%s", output)
	}
	if !strings.Contains(output, "To view step tree:     gh run view 12345 -j <builder>") {
		t.Errorf("Expected step tree footer in output, got:\n%s", output)
	}
}

func TestRunRerun_CompletionReceipt(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Rerun Receipt"), WithCurrentPatchset(4))
	server.OnSearchBuilds(
		FakeBuild("111", "pigweed-linux", "FAILURE", WithBucket("pigweed.try")),
	)

	restore := setRerunExecForTesting(
		func(name string) (string, error) { return "/usr/bin/bb", nil },
		func(ctx context.Context, name string, args []string, stdout, stderr io.Writer) error { return nil },
	)
	defer restore()

	output, err := executeCommand(RootCmd, "run", "rerun", "12345", "--failed")
	if err != nil {
		t.Fatalf("run rerun --failed failed: %v\nOutput: %s", err, output)
	}
	wantReceipt := "✓ Triggered rerun for Change 12345 (Patchset 4)"
	if !strings.Contains(output, wantReceipt) {
		t.Errorf("Expected completion receipt %q in output, got:\n%s", wantReceipt, output)
	}
	if !strings.Contains(output, "Builders: 1 triggered") {
		t.Errorf("Expected 'Builders: 1 triggered' in rerun receipt, got:\n%s", output)
	}
	if !strings.Contains(output, "Next:     gh run watch 12345") {
		t.Errorf("Expected 'Next:     gh run watch 12345' in rerun receipt, got:\n%s", output)
	}

	dryOutput, err := executeCommand(RootCmd, "run", "rerun", "12345", "--failed", "--dry-run")
	if err != nil {
		t.Fatalf("run rerun --failed --dry-run failed: %v\nOutput: %s", err, dryOutput)
	}
	if strings.Contains(dryOutput, wantReceipt) {
		t.Errorf("Did not expect completion receipt on --dry-run, got:\n%s", dryOutput)
	}
}

func TestRunList_CollapsesPassingChecksAndPrintsVerdictAndNext(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Run List Collapse Passing"))
	server.OnSearchBuilds(fakeTenPassOneFailBuilds()...)

	output, err := executeCommand(RootCmd, "run", "list", "12345")
	if err != nil {
		t.Fatalf("run list failed: %v\nOutput: %s", err, output)
	}
	if !strings.Contains(output, "fail-builder") {
		t.Errorf("Expected fail-builder in run list output, got:\n%s", output)
	}
	wantOmitted := "✓  10 passing checks omitted (use --all to list)"
	if !strings.Contains(output, wantOmitted) {
		t.Errorf("Expected %q in run list output, got:\n%s", wantOmitted, output)
	}
	if strings.Contains(output, "pass-builder-01") {
		t.Errorf("Expected individual passing checks to be collapsed in default run list, got:\n%s", output)
	}
	if !strings.Contains(output, "Verdict: FAILED (1 of 11 checks failed)") {
		t.Errorf("Expected Verdict line in run list output, got:\n%s", output)
	}
	if !strings.Contains(output, "Next:    gh run view 12345 --log-failed  (or gh run rerun 12345 --failed)") {
		t.Errorf("Expected Next line in run list output, got:\n%s", output)
	}

	verboseOutput, err := executeCommand(RootCmd, "run", "list", "12345", "-v")
	if err != nil {
		t.Fatalf("run list -v failed: %v\nOutput: %s", err, verboseOutput)
	}
	if !strings.Contains(verboseOutput, "pass-builder-01") || !strings.Contains(verboseOutput, "pass-builder-10") {
		t.Errorf("Expected all passing checks in run list -v output, got:\n%s", verboseOutput)
	}
}

func TestWriteCIVerdictFooter(t *testing.T) {
	tests := []struct {
		name        string
		v           ciVerdict
		wantVerdict string
		wantNext    string
	}{
		{
			name:        "failed",
			v:           ciVerdict{total: 5, failed: 2, passed: 3},
			wantVerdict: "Verdict: FAILED (2 of 5 checks failed)",
			wantNext:    "Next:    gh run view 7 --log-failed  (or gh run rerun 7 --failed)",
		},
		{
			name:        "failed gates only",
			v:           ciVerdict{total: 2, passed: 2, failedGates: []string{"Lint (-1)", "Verified"}},
			wantVerdict: "Verdict: FAILED (Gerrit gates failed: Lint (-1), Verified)",
			wantNext:    "Next:    gh pr view 7 --comments",
		},
		{
			name:        "canceled",
			v:           ciVerdict{total: 4, canceled: 2, passed: 2},
			wantVerdict: "Verdict: CANCELED (2 of 4 checks canceled, likely superseded by a newer patchset)",
			wantNext:    "Next:    gh pr checks 7  (or gh pr edit 7 --cq)",
		},
		{
			name:        "running uses gh run watch by default",
			v:           ciVerdict{total: 3, running: 1, passed: 2},
			wantVerdict: "Verdict: PENDING (1 running, 2 passed)",
			wantNext:    "Next:    gh run watch 7",
		},
		{
			name:        "running honors pendingNext",
			v:           ciVerdict{total: 1, running: 1, pendingNext: "gh pr checks 7 --watch --fail-fast"},
			wantVerdict: "Verdict: PENDING (1 running, 0 passed)",
			wantNext:    "Next:    gh pr checks 7 --watch --fail-fast",
		},
		{
			name:        "only experimental builders",
			v:           ciVerdict{experimental: 2},
			wantVerdict: "Verdict: NO BLOCKING CHECKS (2 non-blocking experimental builders ran)",
			wantNext:    "Next:    gh pr checks 7 --experimental",
		},
		{
			name:        "no checks",
			v:           ciVerdict{},
			wantVerdict: "Verdict: NO CHECKS (CI not scheduled yet, or no tryjobs configured)",
			wantNext:    "Next:    gh pr edit 7 --cq",
		},
		{
			name:        "passed singular",
			v:           ciVerdict{total: 1, passed: 1},
			wantVerdict: "Verdict: PASSED (1 check passed)",
			wantNext:    "Next:    gh pr view 7",
		},
		{
			name:        "passed plural",
			v:           ciVerdict{total: 3, passed: 3},
			wantVerdict: "Verdict: PASSED (3 checks passed)",
			wantNext:    "Next:    gh pr view 7",
		},
		{
			name:        "failed beats gates, canceled, and running",
			v:           ciVerdict{total: 4, failed: 1, canceled: 1, running: 1, passed: 1, failedGates: []string{"Lint"}},
			wantVerdict: "Verdict: FAILED (1 of 4 checks failed)",
			wantNext:    "Next:    gh run view 7 --log-failed",
		},
		{
			name:        "gates beat canceled and running",
			v:           ciVerdict{total: 2, canceled: 1, running: 1, failedGates: []string{"Lint"}},
			wantVerdict: "Verdict: FAILED (Gerrit gates failed: Lint)",
		},
		{
			name:        "canceled beats running",
			v:           ciVerdict{total: 2, canceled: 1, running: 1},
			wantVerdict: "Verdict: CANCELED (1 of 2 checks canceled",
		},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			var sb strings.Builder
			writeCIVerdictFooter(&sb, 7, tt.v)
			out := sb.String()
			if !strings.HasPrefix(out, "\n") {
				t.Errorf("footer must start with a blank line, got %q", out)
			}
			if !strings.Contains(out, tt.wantVerdict) {
				t.Errorf("missing %q in:\n%s", tt.wantVerdict, out)
			}
			if tt.wantNext != "" && !strings.Contains(out, tt.wantNext) {
				t.Errorf("missing %q in:\n%s", tt.wantNext, out)
			}
			if n := strings.Count(out, "Verdict:"); n != 1 {
				t.Errorf("want exactly one Verdict: line, got %d:\n%s", n, out)
			}
			if n := strings.Count(out, "Next:"); n != 1 {
				t.Errorf("want exactly one Next: line, got %d:\n%s", n, out)
			}
		})
	}
}

func TestTallyCIVerdict_FailsClosedAndSkipsExperimental(t *testing.T) {
	builds := []bbBuild{
		FakeBuild("1", "ok", "SUCCESS"),
		FakeBuild("2", "weird", "WHO_KNOWS"),
		FakeBuild("3", "stopped", "CANCELED"),
		FakeBuild("4", "busy", "SCHEDULED"),
		FakeBuild("5", "exp", "FAILURE", WithCritical("NO")),
	}
	got := tallyCIVerdict(builds)
	want := ciVerdict{total: 4, failed: 1, canceled: 1, running: 1, passed: 1, experimental: 1}
	if got.total != want.total || got.failed != want.failed || got.canceled != want.canceled ||
		got.running != want.running || got.passed != want.passed || got.experimental != want.experimental {
		t.Errorf("tallyCIVerdict() = %+v, want %+v", got, want)
	}
}

func TestRunListAndView_AllPassingCollapsedAndExpandedWithAll(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("All Green Change"))
	var builds []bbBuild
	for i := 1; i <= 6; i++ {
		builds = append(builds, FakeBuild(fmt.Sprintf("%d", i), fmt.Sprintf("pass-builder-%d", i), "SUCCESS"))
	}
	server.OnSearchBuilds(builds...)

	listOut, err := executeCommand(RootCmd, "run", "list", "12345")
	if err != nil {
		t.Fatalf("run list failed: %v\nOutput: %s", err, listOut)
	}
	if !strings.Contains(listOut, "All 6 checks passed (use --all to list)") || strings.Contains(listOut, "STATUS") || strings.Contains(listOut, "pass-builder-1") {
		t.Errorf("run list collapsed = %q, want summary line without STATUS header or builder rows", listOut)
	}

	listAllOut, err := executeCommand(RootCmd, "run", "list", "12345", "--all")
	if err != nil {
		t.Fatalf("run list --all failed: %v\nOutput: %s", err, listAllOut)
	}
	if !strings.Contains(listAllOut, "pass-builder-1") || !strings.Contains(listAllOut, "pass-builder-6") {
		t.Errorf("run list --all = %q, want all 6 passing builders", listAllOut)
	}

	viewOut, err := executeCommand(RootCmd, "run", "view", "12345")
	if err != nil {
		t.Fatalf("run view failed: %v\nOutput: %s", err, viewOut)
	}
	if !strings.Contains(viewOut, "All 6 checks passed (use --all to list)") || strings.Contains(viewOut, "pass-builder-1") {
		t.Errorf("run view collapsed = %q, want collapsed all-passing summary without builder rows", viewOut)
	}
}

func TestRunList_BuilderModeSingleAndBatch(t *testing.T) {
	NewMockGit(t)
	server := NewMockGerritServer(t)

	server.On("POST", "/prpc/buildbucket.v2.Builds/SearchBuilds", func(w http.ResponseWriter, r *http.Request) {
		var req bbSearchBuildsRequest
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Errorf("decode SearchBuilds: %v", err)
			http.Error(w, err.Error(), http.StatusBadRequest)
			return
		}
		if req.Predicate.Builder != nil && req.Predicate.Builder.Builder == "unbuilt-builder" {
			server.RespondJSON(w, http.StatusOK, map[string]any{"builds": []bbBuild{}})
			return
		}
		if req.Predicate.Builder == nil || req.Predicate.Builder.Builder != "pigweed-linux-bazel" {
			t.Errorf("unexpected SearchBuilds builder predicate: %+v", req.Predicate)
		}
		if req.Predicate.Status != "ENDED_MASK" {
			t.Errorf("SearchBuilds status = %q, want ENDED_MASK", req.Predicate.Status)
		}
		if req.PageSize != 3 {
			t.Errorf("SearchBuilds pageSize = %d, want 3", req.PageSize)
		}
		server.RespondJSON(w, http.StatusOK, map[string]any{
			"builds": []bbBuild{{
				ID:         "87000000001",
				Number:     102,
				Status:     "FAILURE",
				CreateTime: "2026-11-09T10:00:00Z",
				StartTime:  "2026-11-09T10:00:05Z",
				EndTime:    "2026-11-09T10:02:05Z",
			}},
		})
	})

	server.OnBuildsBatch(func(sub bbBatchSubRequest) bbBatchSubResponse {
		if sub.SearchBuilds == nil || sub.SearchBuilds.Predicate.Builder == nil {
			t.Errorf("expected searchBuilds builder predicate: %+v", sub)
			return BatchErrorResp(3, "missing searchBuilds builder predicate")
		}
		switch sub.SearchBuilds.Predicate.Builder.Builder {
		case "restricted-builder":
			return BatchErrorResp(7, "permission denied")
		case "unbuilt-builder":
			return BatchSearchResp()
		default:
			var idx int
			if _, err := fmt.Sscanf(sub.SearchBuilds.Predicate.Builder.Builder, "builder-%d", &idx); err != nil {
				t.Errorf("unexpected builder %q: %v", sub.SearchBuilds.Predicate.Builder.Builder, err)
				return BatchErrorResp(3, "unexpected builder")
			}
			return BatchSearchResp(bbBuild{
				ID:         fmt.Sprintf("88000000%03d", idx),
				Number:     200 + idx,
				Status:     "SUCCESS",
				CreateTime: "2026-11-09T11:00:00Z",
			})
		}
	})

	// 1. Single builder via -w/--workflow (text + Verdict/Next)
	textOut, err := executeCommand(RootCmd, "run", "list", "-w", "luci.pigweed.prod.ci/pigweed-linux-bazel", "-L", "3", "-s", "completed")
	if err != nil {
		t.Fatalf("single builder run list failed: %v\nOutput: %s", err, textOut)
	}
	if server.CallCount("POST", "/prpc/buildbucket.v2.Builds/SearchBuilds") != 1 {
		t.Errorf("SearchBuilds calls = %d, want 1", server.CallCount("POST", "/prpc/buildbucket.v2.Builds/SearchBuilds"))
	}
	if !strings.Contains(textOut, "Verdict: FAILED") || !strings.Contains(textOut, "gh run view 87000000001 --log-failed") {
		t.Errorf("unexpected single-builder text output:\n%s", textOut)
	}

	// 2. Multi-chunk (>50 builders) batch via -w - (stdin) returns flat []CheckItem + partial RPC warning
	var stdinLines []string
	for i := range 53 {
		stdinLines = append(stdinLines, fmt.Sprintf("pigweed/prod.ci/builder-%02d", i))
	}
	stdinLines = append(stdinLines, "pigweed/prod.ci/unbuilt-builder", "pigweed/prod.ci/restricted-builder")

	var stdoutBuf, stderrBuf strings.Builder
	err = executeCommandIO(
		RootCmd,
		strings.NewReader(strings.Join(stdinLines, "\n")+"\n"),
		&stdoutBuf,
		&stderrBuf,
		"run", "list", "-w", "-", "-L", "3", "--status", "completed", "--json",
	)
	if err != nil {
		t.Fatalf("batch builder run list failed: %v\nStderr: %s", err, stderrBuf.String())
	}
	if got := server.CallCount("POST", "/prpc/buildbucket.v2.Builds/Batch"); got != 2 {
		t.Errorf("Batch calls = %d, want 2 chunks for 55 builders", got)
	}
	if !strings.Contains(stderrBuf.String(), "Warning: pigweed/prod.ci/restricted-builder: permission denied") {
		t.Errorf("expected partial error warning on stderr, got: %q", stderrBuf.String())
	}

	var parsed []CheckItem
	if err := json.Unmarshal([]byte(stdoutBuf.String()), &parsed); err != nil {
		t.Fatalf("failed to decode flat []CheckItem JSON: %v\nStdout: %s", err, stdoutBuf.String())
	}
	if len(parsed) != 53 {
		t.Fatalf("len(parsed) = %d, want 53 flat CheckItem entries", len(parsed))
	}
	if parsed[0].Project != "pigweed" || parsed[0].Bucket != "prod.ci" || parsed[0].Name != "builder-00" || parsed[0].Number != 200 || parsed[0].CreateTime != "2026-11-09T11:00:00Z" {
		t.Errorf("parsed[0] = %+v, want CheckItem with project/bucket/name/number/createTime", parsed[0])
	}
	if parsed[52].Name != "builder-52" || parsed[52].ID != "88000000052" || parsed[52].Number != 252 {
		t.Errorf("parsed[52] = %+v, want builder-52 (ID 88000000052, Number 252)", parsed[52])
	}

	// Empty builder query with --json emits [] rather than null
	stdoutBuf.Reset()
	stderrBuf.Reset()
	err = executeCommandIO(
		RootCmd,
		strings.NewReader("pigweed/prod.ci/unbuilt-builder\n"),
		&stdoutBuf,
		&stderrBuf,
		"run", "list", "-w", "pigweed/prod.ci/unbuilt-builder", "--json",
	)
	if err != nil {
		t.Fatalf("empty builder run list --json failed: %v", err)
	}
	if strings.TrimSpace(stdoutBuf.String()) != "[]" {
		t.Errorf("empty builder run list --json = %q, want []", stdoutBuf.String())
	}

	// 3. Invalid --status, --limit, and -w fail closed
	if _, err := executeCommand(RootCmd, "run", "list", "-w", "pigweed/prod.ci/a", "--status", "bogus"); err == nil || !strings.Contains(err.Error(), "invalid --status") {
		t.Errorf("expected invalid --status error, got: %v", err)
	}
	if _, err := executeCommand(RootCmd, "run", "list", "-w", "pigweed/prod.ci/a", "-L", "0"); err == nil || !strings.Contains(err.Error(), "invalid --limit") {
		t.Errorf("expected invalid --limit error, got: %v", err)
	}
	if _, err := executeCommand(RootCmd, "run", "list", "-w", "badselector"); err == nil || !strings.Contains(err.Error(), "invalid LUCI builder selector") {
		t.Errorf("expected invalid selector error, got: %v", err)
	}
	if sel, err := ParseBuilderSelector("projA/luci.projA.ci/builder", ""); err != nil || sel.Project != "projA" || sel.Bucket != "ci" || sel.Builder != "builder" {
		t.Errorf("ParseBuilderSelector(3-part luci bucket) = (%+v, %v), want projA/ci/builder", sel, err)
	}
	for _, badSel := range []string{"projA/luci.projB.ci/builder", "projA/luci.projA/builder"} {
		if _, err := ParseBuilderSelector(badSel, ""); err == nil || !strings.Contains(err.Error(), "invalid LUCI builder selector") {
			t.Errorf("expected invalid LUCI builder selector for %q, got: %v", badSel, err)
		}
	}
}

func TestRunList_BuilderMode_ExperimentalAndCanceledVerdict(t *testing.T) {
	NewMockGit(t)
	server := NewMockGerritServer(t)
	server.On("POST", "/prpc/buildbucket.v2.Builds/SearchBuilds", func(w http.ResponseWriter, r *http.Request) {
		var req bbSearchBuildsRequest
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Errorf("decode SearchBuilds: %v", err)
			http.Error(w, err.Error(), http.StatusBadRequest)
			return
		}
		status := "FAILURE"
		if req.Predicate.Status == "CANCELED" {
			status = "CANCELED"
		}
		server.RespondJSON(w, http.StatusOK, map[string]any{
			"builds": []bbBuild{{
				ID:         "87000000099",
				Number:     99,
				Status:     status,
				CreateTime: "2026-11-09T10:00:00Z",
				Input:      &bbInput{Experiments: []string{"luci.non_production"}},
			}},
		})
	})

	// Explicitly queried non-production (*.dev.ci) builder returns its builds without requiring -e
	devOut, err := executeCommand(RootCmd, "run", "list", "-w", "pigweed/pigweed.dev.ci/pigweed-linux-bazel")
	if err != nil {
		t.Fatalf("dev builder run list failed: %v\nOutput: %s", err, devOut)
	}
	if !strings.Contains(devOut, "87000000099") || !strings.Contains(devOut, "Verdict: FAILED (1 of 1 builds failed)") {
		t.Errorf("expected non-production builder failure verdict without -e, got:\n%s", devOut)
	}

	// Canceled builds emit Verdict: CANCELED instead of Verdict: PASSED (0 builds passed)
	cancOut, err := executeCommand(RootCmd, "run", "list", "-w", "pigweed/pigweed.ci/pigweed-linux-bazel", "--status", "canceled")
	if err != nil {
		t.Fatalf("canceled builder run list failed: %v\nOutput: %s", err, cancOut)
	}
	if !strings.Contains(cancOut, "Verdict: CANCELED (1 of 1 builds canceled)") {
		t.Errorf("expected Verdict: CANCELED, got:\n%s", cancOut)
	}
}

func TestRunList_ChangeScopedWorkflowFilterAndDefaultProject(t *testing.T) {
	NewMockGit(t)
	server := NewMockGerritServer(t)
	server.OnDefaultChange(12345, WithSubject("Scoped Change"))
	server.OnSearchBuilds(
		FakeBuild("101", "linux-bazel", "FAILURE"),
		FakeBuild("102", "mac-bazel", "SUCCESS"),
	)

	jsonOut, err := executeCommand(RootCmd, "run", "list", "12345", "-w", "linux-bazel", "-s", "failure", "-L", "1", "--json")
	if err != nil {
		t.Fatalf("change-scoped run list -w --json failed: %v\nOutput: %s", err, jsonOut)
	}
	var items []CheckItem
	if err := json.Unmarshal([]byte(jsonOut), &items); err != nil {
		t.Fatalf("decode CheckItem[]: %v\n%s", err, jsonOut)
	}
	if len(items) != 1 || items[0].Name != "linux-bazel" {
		t.Errorf("items = %+v, want single linux-bazel item", items)
	}

	emptyOut, err := executeCommand(RootCmd, "run", "list", "12345", "-w", "missing-builder", "--json")
	if err != nil {
		t.Fatalf("change-scoped non-matching -w --json failed: %v", err)
	}
	if strings.TrimSpace(emptyOut) != "[]" {
		t.Errorf("empty change-scoped -w --json = %q, want []", emptyOut)
	}

	// 2-part <bucket>/<builder> selector resolves default project from ci.buildbucket_project, and all-fail Batch errors fail closed.
	cfgDir := t.TempDir()
	if err := os.WriteFile(filepath.Join(cfgDir, ".ghish.toml"), []byte("[ci]\nbuildbucket_project = \"my-proj\"\n"), 0644); err != nil {
		t.Fatalf("write .ghish.toml: %v", err)
	}
	MockCWD = cfgDir
	server.On("POST", "/prpc/buildbucket.v2.Builds/SearchBuilds", func(w http.ResponseWriter, r *http.Request) {
		var req bbSearchBuildsRequest
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Errorf("decode SearchBuilds: %v", err)
			http.Error(w, err.Error(), http.StatusBadRequest)
			return
		}
		if req.Predicate.Builder == nil || req.Predicate.Builder.Project != "my-proj" || req.Predicate.Builder.Bucket != "ci" || req.Predicate.Builder.Builder != "linux-gn" {
			t.Errorf("unexpected 2-part selector predicate: %+v", req.Predicate.Builder)
		}
		server.RespondJSON(w, http.StatusOK, map[string]any{"builds": []bbBuild{{ID: "87000000088", Status: "SUCCESS"}}})
	})
	twoPartOut, err := executeCommand(RootCmd, "run", "list", "-w", "ci/linux-gn", "--json")
	if err != nil || !strings.Contains(twoPartOut, "87000000088") {
		t.Errorf("2-part selector run list = (%q, %v), want build 87000000088", twoPartOut, err)
	}

	server.OnBuildsBatch(func(bbBatchSubRequest) bbBatchSubResponse {
		return BatchErrorResp(7, "denied")
	})
	if _, err := executeCommand(RootCmd, "run", "list", "-w", "my-proj/ci/a", "-w", "my-proj/ci/b"); err == nil || !strings.Contains(err.Error(), "SearchBuilds failed for all 2 builders") {
		t.Errorf("expected all-fail Batch error, got: %v", err)
	}
}

func TestRunView_DirectBuildID_SingleAndBatch_JSONAndStdin(t *testing.T) {
	server := NewMockGerritServer(t)

	server.On("POST", "/prpc/buildbucket.v2.Builds/GetBuild", func(w http.ResponseWriter, r *http.Request) {
		var req bbGetBuildRequest
		if err := json.NewDecoder(r.Body).Decode(&req); err != nil {
			t.Errorf("decode GetBuild: %v", err)
			http.Error(w, err.Error(), http.StatusBadRequest)
			return
		}
		for _, field := range []string{"input.gitiles_commit", "input.gerrit_changes", "create_time", "steps"} {
			if !strings.Contains(req.Mask.Fields, field) {
				t.Errorf("GetBuild mask missing %q in %q", field, req.Mask.Fields)
			}
		}
		server.RespondJSON(w, http.StatusOK, map[string]any{
			"id":         "87000000011",
			"number":     42,
			"builder":    map[string]any{"project": "pigweed", "bucket": "try", "builder": "linux-build"},
			"status":     "FAILURE",
			"createTime": "2026-11-09T10:00:00Z",
			"startTime":  "2026-11-09T10:01:00Z",
			"endTime":    "2026-11-09T10:02:00Z",
			"input": map[string]any{
				"gerritChanges": []map[string]any{
					// ProtoJSON string change + numeric patchset verify FlexInt64 decoding.
					{"host": "pigweed-review.googlesource.com", "project": "pigweed/pigweed", "change": "467905", "patchset": 12},
				},
			},
			"steps": []LUCIStep{
				FakeStep("setup", "SUCCESS"),
				FakeStep("compile", "FAILURE", WithStepSummary("compile failed")),
			},
		})
	})

	server.OnBuildsBatch(func(sub bbBatchSubRequest) bbBatchSubResponse {
		id := sub.GetBuild.ID
		switch id {
		case "87000000011":
			det := FakeBuildDetails(id, "linux-build", "FAILURE", WithSteps(FakeStep("compile", "FAILURE")))
			det.Number = 42
			det.Builder.Bucket = "ci"
			return BatchGetResp(det)
		case "87000000012":
			det := FakeBuildDetails(id, "mac-build", "SUCCESS", WithSteps(FakeStep("build", "SUCCESS")))
			det.Number = 43
			det.Builder.Bucket = "ci"
			return BatchGetResp(det)
		default:
			return BatchErrorResp(5, "build not found")
		}
	})

	// 1. Single positional Buildbucket ID returns object with Steps preserved even without -v.
	singleOut, err := executeCommand(RootCmd, "run", "view", "87000000011", "--json")
	if err != nil {
		t.Fatalf("single direct run view --json failed: %v\nOutput: %s", err, singleOut)
	}
	var single LUCIBuildDetails
	if err := json.Unmarshal([]byte(singleOut), &single); err != nil {
		t.Fatalf("unmarshal single LUCIBuildDetails: %v\n%s", err, singleOut)
	}
	if single.Number != 42 || len(single.Steps) != 2 || single.Input == nil || len(single.Input.GerritChanges) != 1 || single.Input.GerritChanges[0].Change != 467905 || single.Input.GerritChanges[0].Patchset != 12 {
		t.Errorf("unexpected single build JSON fields: %+v", single)
	}
	if strings.Contains(singleOut, "failedSteps") || strings.Contains(singleOut, "cleanedSummary") {
		t.Errorf("unexpected derived fields in LUCIBuildDetails JSON:\n%s", singleOut)
	}

	// 2. Single build ID via '-' stdin still emits a JSON array ([]*LUCIBuildDetails) with steps preserved.
	var stdinOut, stdinErr strings.Builder
	err = executeCommandIO(RootCmd, strings.NewReader("87000000011\n"), &stdinOut, &stdinErr, "run", "view", "-", "--json")
	if err != nil {
		t.Fatalf("stdin single-ID run view --json failed: %v\nStderr: %s", err, stdinErr.String())
	}
	var stdinList []*LUCIBuildDetails
	if err := json.Unmarshal([]byte(stdinOut.String()), &stdinList); err != nil {
		t.Fatalf("expected []LUCIBuildDetails JSON array from stdin '-': %v\n%s", err, stdinOut.String())
	}
	if len(stdinList) != 1 || len(stdinList[0].Steps) != 2 {
		t.Errorf("stdinList = %+v, want 1 item with 2 steps preserved", stdinList)
	}

	// 3. Multi-ID positional batches via Builds/Batch, warns on stderr for partial errors, keeps steps without -v.
	var batchOut, batchErr strings.Builder
	err = executeCommandIO(RootCmd, strings.NewReader(""), &batchOut, &batchErr, "run", "view", "87000000011", "87000000012", "87000000013", "--json")
	if err != nil {
		t.Fatalf("batch run view --json failed: %v\nStderr: %s", err, batchErr.String())
	}
	if gotGet, gotBatch := server.CallCount("POST", "/prpc/buildbucket.v2.Builds/GetBuild"), server.CallCount("POST", "/prpc/buildbucket.v2.Builds/Batch"); gotGet != 2 || gotBatch != 1 {
		t.Errorf("RPC counts = (GetBuild=%d, Batch=%d), want (2, 1)", gotGet, gotBatch)
	}
	if !strings.Contains(batchErr.String(), "Warning: failed to get details for build 87000000013: build not found") {
		t.Errorf("expected partial error warning on stderr, got: %q", batchErr.String())
	}
	var batchList []*LUCIBuildDetails
	if err := json.Unmarshal([]byte(batchOut.String()), &batchList); err != nil {
		t.Fatalf("unmarshal batch []*LUCIBuildDetails: %v\n%s", err, batchOut.String())
	}
	if len(batchList) != 3 || len(batchList[0].Steps) != 1 || batchList[1].Status != "SUCCESS" || batchList[2].Error != "build not found" {
		t.Errorf("unexpected batchList: %+v", batchList)
	}

	// 4. Multi-ID text output renders step trees + Verdict:/Next: footer.
	var textOut, textErr strings.Builder
	if err := executeCommandIO(RootCmd, strings.NewReader(""), &textOut, &textErr, "run", "view", "87000000011", "87000000012"); err != nil {
		t.Fatalf("batch text run view failed: %v\nStderr: %s", err, textErr.String())
	}
	if !strings.Contains(textOut.String(), "Steps for linux-build (Build 87000000011)") || !strings.Contains(textOut.String(), "Verdict: FAILED (1 of 2 builds failed)") {
		t.Errorf("unexpected batch text output:\n%s", textOut.String())
	}
}

func TestRunView_DirectBuildID_Batch_LogFailed_AndErrors(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnString("GET", "/logs/build1", http.StatusOK, "text/plain", "error: batch log line 1\n")
	server.OnBuildsBatch(func(sub bbBatchSubRequest) bbBatchSubResponse {
		id := sub.GetBuild.ID
		switch id {
		case "87000000021":
			det := FakeBuildDetails(id, "linux-build", "FAILURE", WithSteps(
				FakeStep("build", "FAILURE"),
				FakeStep("build|canceled_sibling", "CANCELED"),
				FakeStep("build|compile", "FAILURE", WithStepLogs(LUCILog{Name: "stdout", URL: server.URL + "/logs/build1"})),
				FakeStep("build|compile|logs", "FAILURE"),
				FakeStep("build|compile|easy rerun cmd", "FAILURE"),
			))
			det.Builder.Bucket = "ci"
			return BatchGetResp(det)
		case "87000000022":
			det := FakeBuildDetails(id, "mac-build", "SUCCESS")
			det.Builder.Bucket = "ci"
			return BatchGetResp(det)
		case "87000000023":
			return BatchErrorResp(5, "not found")
		default:
			det := FakeBuildDetails(id, "linux-build", "SUCCESS")
			det.Builder.Bucket = "ci"
			return BatchGetResp(det)
		}
	})

	// 1. Stdin batch with --log-failed --json selects leaf failing step (skipping |logs, |easy rerun cmd, CANCELED) and URL fallback.
	var logOut, logErr strings.Builder
	err := executeCommandIO(
		RootCmd,
		strings.NewReader("87000000021\n87000000022\n87000000023\n"),
		&logOut, &logErr,
		"run", "view", "-", "--log-failed", "--json",
	)
	if err != nil {
		t.Fatalf("stdin batch --log-failed --json failed: %v\nStderr: %s", err, logErr.String())
	}
	var reports []FailureReport
	if err := json.Unmarshal([]byte(logOut.String()), &reports); err != nil {
		t.Fatalf("unmarshal []FailureReport: %v\n%s", err, logOut.String())
	}
	if len(reports) != 1 || reports[0].FailedStep != "build|compile" || reports[0].LogName != "stdout" || !strings.Contains(reports[0].LogSnippet, "error: batch log line 1") {
		t.Errorf("unexpected failure reports: %+v", reports)
	}

	// 2. All-passing batch with --log-failed --json emits empty array [] (not null).
	server.OnGetBuild(FakeBuildDetails("87000000022", "mac-build", "SUCCESS"))
	var emptyOut, emptyErr strings.Builder
	if err := executeCommandIO(RootCmd, strings.NewReader("87000000022\n"), &emptyOut, &emptyErr, "run", "view", "-", "--log-failed", "--json"); err != nil {
		t.Fatalf("all-passing stdin --log-failed --json failed: %v\nStderr: %s", err, emptyErr.String())
	}
	if strings.TrimSpace(emptyOut.String()) != "[]" {
		t.Errorf("empty batch --log-failed --json = %q, want []", emptyOut.String())
	}

	// 3. Invalid stdin, mixed positional args, Busytown batch, and -j + batch fail cleanly.
	var tmpOut, tmpErr strings.Builder
	if err := executeCommandIO(RootCmd, strings.NewReader("not-an-id\n"), &tmpOut, &tmpErr, "run", "view", "-"); err == nil || !strings.Contains(err.Error(), "invalid Buildbucket build ID") {
		t.Errorf("expected invalid stdin ID error, got: %v", err)
	}
	if err := executeCommandIO(RootCmd, strings.NewReader("\n"), &tmpOut, &tmpErr, "run", "view", "-"); err == nil || !strings.Contains(err.Error(), "no Buildbucket build IDs provided") {
		t.Errorf("expected empty stdin error, got: %v", err)
	}
	if _, err := executeCommand(RootCmd, "run", "view", "P99164207", "87000000021"); err == nil || !strings.Contains(err.Error(), "Buildbucket build IDs only") {
		t.Errorf("expected Busytown batch rejection, got: %v", err)
	}
	if _, err := executeCommand(RootCmd, "run", "view", "87000000021", "not-a-build-id"); err == nil || !strings.Contains(err.Error(), "invalid Buildbucket build ID") {
		t.Errorf("expected mixed positional arg error, got: %v", err)
	}
	if _, err := executeCommand(RootCmd, "run", "view", "87000000021", "87000000022", "-j", "linux"); err == nil || !strings.Contains(err.Error(), "--job (-j) and --target cannot be combined") {
		t.Errorf("expected -j batch rejection, got: %v", err)
	}
	if _, err := executeCommand(RootCmd, "run", "view", "-", "87000000021"); err == nil || !strings.Contains(err.Error(), "cannot be combined with positional arguments") {
		t.Errorf("expected '-' + positional arg rejection, got: %v", err)
	}
	if _, err := executeCommand(RootCmd, "run", "view", "87000000021", "-j", "compile"); err == nil || !strings.Contains(err.Error(), "--job (-j) and --target cannot be combined") {
		t.Errorf("expected single positional build ID + -j rejection, got: %v", err)
	}

	// 4. Chunking >8 build IDs splits across multiple Builds/Batch RPCs, canceled context fails fast, and all-fail fails closed.
	tenIDs := make([]string, 10)
	for i := range tenIDs {
		tenIDs[i] = fmt.Sprintf("870000001%02d", i)
	}
	client := NewLUCIClient(server.URL, server.Server.Client())
	chunked, err := client.GetBuildDetailsBatch(t.Context(), tenIDs)
	if err != nil || len(chunked) != 10 {
		t.Fatalf("GetBuildDetailsBatch(10) = (%d items, %v), want 10 items", len(chunked), err)
	}

	server.OnBuildsBatch(func(bbBatchSubRequest) bbBatchSubResponse {
		return BatchErrorResp(5, "not found")
	})
	if _, err := client.GetBuildDetailsBatch(t.Context(), []string{"87000000091", "87000000092"}); err == nil || !strings.Contains(err.Error(), "GetBuild failed for all 2 builds") {
		t.Errorf("expected all-fail GetBuildDetailsBatch error, got: %v", err)
	}

	canceledCtx, cancel := context.WithCancel(t.Context())
	defer cancel()
	server.On("GET", "/logs/cancel-me", func(w http.ResponseWriter, r *http.Request) {
		cancel()
		w.WriteHeader(http.StatusOK)
		_, _ = w.Write([]byte("error: interrupted\n"))
	})
	server.OnGetBuild(FakeBuildDetails("87000000099", "linux-build", "FAILURE",
		WithSteps(FakeStep("compile", "FAILURE", WithStepLogs(FakeLog("stdout", server.URL+"/logs/cancel-me")))),
	))
	cancelCmd := &cobra.Command{}
	cancelCmd.SetContext(canceledCtx)
	cancelCmd.SetOut(io.Discard)
	cancelCmd.SetErr(io.Discard)
	prevLogFailed := runViewLogFailed
	runViewLogFailed = true
	defer func() { runViewLogFailed = prevLogFailed }()
	if err := runDirectBuildbucketView(cancelCmd, client, []string{"87000000099"}, false, true); !errors.Is(err, context.Canceled) {
		t.Errorf("expected context.Canceled from runDirectBuildbucketView --log-failed, got: %v", err)
	}
}

func TestRunView_SharedLeafFailingSteps(t *testing.T) {
	NewMockGit(t)
	logSrv := newLogServer(t, http.StatusOK, "error: compile failure\n")
	build := FakeBuildDetails("87000000031", "linux-build", "FAILURE", WithSteps(
		FakeStep("build", "FAILURE"),
		FakeStep("build|canceled_sub", "CANCELED"),
		FakeStep("build|compile", "FAILURE", WithStepSummary("ninja failed"), WithStepLogs(FakeLog("stdout", logSrv.URL+"/stdout"))),
		FakeStep("build|compile|logs", "FAILURE"),
		FakeStep("build|compile|easy rerun cmd", "FAILURE"),
	))

	stepsText := FormatBuildStepsVerbose(build, false)
	if !strings.Contains(stepsText, "compile") || strings.Contains(stepsText, "easy rerun cmd") || strings.Contains(stepsText, "|logs") || strings.Contains(stepsText, "canceled_sub") {
		t.Errorf("FormatBuildStepsVerbose did not isolate leaf failing step cleanly:\n%s", stepsText)
	}
	rep := NewLUCIClient("", logSrv.Client()).ExtractFailureReport(t.Context(), build, 50)
	if rep == nil || rep.FailedStep != "build|compile" {
		t.Errorf("ExtractFailureReport FailedStep = %+v, want build|compile", rep)
	}
}

func TestRunView_LogFailed_WindowedEarlyErrorAndFullLog(t *testing.T) {
	server := NewMockGerritServer(t)

	var logLines []string
	for i := 1; i <= 500; i++ {
		switch i {
		case 40:
			logLines = append(logLines, "\x1b[31mpw_status/status.cc:12:5: error: expected ';'\x1b[0m\x1b]0;title\x07")
		case 499:
			logLines = append(logLines, "Final summary: 1 target failed.")
		default:
			logLines = append(logLines, fmt.Sprintf("[%03d/500] compiling target_%03d.cc", i, i))
		}
	}
	fullLogBody := strings.Join(logLines, "\n") + "\n"
	server.OnString("GET", "/logs/window-test", http.StatusOK, "text/plain", fullLogBody)
	server.OnGetBuild(FakeBuildDetails("87000000041", "linux-build", "FAILURE",
		WithSteps(FakeStep("compile", "FAILURE",
			WithStepLogs(FakeLog("stdout", server.URL+"/logs/window-test")),
		)),
	))

	// 1. Text --log-failed preserves both early error (line 40), omission marker, and tail (line 499).
	textOut, err := executeCommand(RootCmd, "run", "view", "87000000041", "--log-failed")
	if err != nil {
		t.Fatalf("run view --log-failed failed: %v\nOutput: %s", err, textOut)
	}
	if !strings.Contains(textOut, "pw_status/status.cc:12:5: error: expected ';'") {
		t.Errorf("expected early compiler error in --log-failed text output, got:\n%s", textOut)
	}
	if !strings.Contains(textOut, "Final summary: 1 target failed.") {
		t.Errorf("expected tail summary in --log-failed text output, got:\n%s", textOut)
	}
	if !strings.Contains(textOut, "lines omitted ...]") {
		t.Errorf("expected windowed omission marker in --log-failed text output, got:\n%s", textOut)
	}
	if strings.Contains(textOut, "\x1b") {
		t.Errorf("expected ANSI CSI/OSC sequences stripped, got:\n%s", textOut)
	}

	// 2. JSON --log-failed emits the same windowed snippet without truncation to 25 lines.
	jsonOut, err := executeCommand(RootCmd, "run", "view", "87000000041", "--log-failed", "--json")
	if err != nil {
		t.Fatalf("run view --log-failed --json failed: %v\nOutput: %s", err, jsonOut)
	}
	var reps []FailureReport
	if err := json.Unmarshal([]byte(jsonOut), &reps); err != nil {
		t.Fatalf("unmarshal []FailureReport: %v\n%s", err, jsonOut)
	}
	if len(reps) != 1 || !strings.Contains(reps[0].LogSnippet, "pw_status/status.cc:12:5: error: expected ';'") || !strings.Contains(reps[0].LogSnippet, "Final summary: 1 target failed.") {
		t.Errorf("unexpected JSON --log-failed windowed report: %+v", reps)
	}

	// 3. --log outputs the complete sanitized log without window omission.
	fullOut, err := executeCommand(RootCmd, "run", "view", "87000000041", "--log")
	if err != nil {
		t.Fatalf("run view --log failed: %v\nOutput: %s", err, fullOut)
	}
	if !strings.Contains(fullOut, "[001/500] compiling target_001.cc") || !strings.Contains(fullOut, "[500/500] compiling target_500.cc") {
		t.Errorf("expected full unsliced log under --log, got len=%d", len(fullOut))
	}
	if strings.Contains(fullOut, "\x1b") {
		t.Errorf("expected ANSI sequences stripped in --log output")
	}

	// 4. 40-line log (between 26 and 60 lines) is preserved in full by text --log-failed without truncating back to 25 lines.
	var mediumLines []string
	for i := 1; i <= 40; i++ {
		mediumLines = append(mediumLines, fmt.Sprintf("medium line %02d", i))
	}
	server.OnString("GET", "/logs/medium-test", http.StatusOK, "text/plain", strings.Join(mediumLines, "\n")+"\n")
	server.OnGetBuild(FakeBuildDetails("87000000042", "linux-build", "FAILURE",
		WithSteps(FakeStep("compile", "FAILURE",
			WithStepLogs(FakeLog("stdout", server.URL+"/logs/medium-test")),
		)),
	))
	medOut, err := executeCommand(RootCmd, "run", "view", "87000000042", "--log-failed")
	if err != nil {
		t.Fatalf("run view --log-failed (40 lines) failed: %v\nOutput: %s", err, medOut)
	}
	if !strings.Contains(medOut, "medium line 01") || !strings.Contains(medOut, "medium line 40") {
		t.Errorf("expected all 40 lines preserved without 25-line truncation, got:\n%s", medOut)
	}
}

func TestBuildbucketRerun(t *testing.T) {
	ch := ChangeRef{Host: "example.com", Project: "platform/infra", ChangeID: 100, Patchset: 5}

	t.Run("preserves spaces in builder name and runs bb", func(t *testing.T) {
		var gotBin string
		var gotArgs []string
		t.Cleanup(setRerunExecForTesting(
			func(file string) (string, error) { return "/opt/bin/" + file, nil },
			func(_ context.Context, name string, args []string, stdout, _ io.Writer) error {
				gotBin, gotArgs = name, args
				_, _ = io.WriteString(stdout, "scheduled\n")
				return nil
			},
		))
		args, err := buildRerunArgs("proj", "try", ch, "Linux Tests (dbg)")
		if err != nil {
			t.Fatalf("buildRerunArgs() failed: %v", err)
		}
		var stdout, stderr bytes.Buffer
		if err := rerunCheck(t.Context(), args, "", &stdout, &stderr); err != nil {
			t.Fatalf("rerunCheck() failed: %v", err)
		}
		wantArgs := []string{"add", "-cl", "https://example.com/c/platform/infra/+/100/5", "proj/try/Linux Tests (dbg)"}
		if gotBin != "/opt/bin/bb" || !slices.Equal(gotArgs, wantArgs) {
			t.Errorf("exec = (%q, %q), want (/opt/bin/bb, %q)", gotBin, gotArgs, wantArgs)
		}
	})

	t.Run("missing bb reports manual command and hint", func(t *testing.T) {
		t.Cleanup(setRerunExecForTesting(
			func(string) (string, error) { return "", exec.ErrNotFound },
			nil,
		))
		args := []string{"add", "-cl", "https://example.com/c/r/+/1/1", "proj/try/b"}
		err := rerunCheck(t.Context(), args, "(Hint: ./pw presubmit)", io.Discard, io.Discard)
		if err == nil || !strings.Contains(err.Error(), "'bb' CLI not found on PATH") || !strings.Contains(err.Error(), "(Hint: ./pw presubmit)") {
			t.Errorf("rerunCheck(missing bb) = %v", err)
		}
	})

	t.Run("rejects incomplete target instead of substituting Gerrit repo path", func(t *testing.T) {
		if _, err := buildRerunArgs("", "try", ch, "my-builder"); err == nil {
			t.Error("expected error when Buildbucket project is empty")
		}
		if _, err := buildRerunArgs("proj", "", ch, "my-builder"); err == nil {
			t.Error("expected error when Buildbucket bucket is empty")
		}
	})

	t.Run("RerunBuilds fails closed when build omits project", func(t *testing.T) {
		prov := &BuildbucketProvider{ProjectConfig: &ProjectConfig{CI: CISettings{BuildbucketProject: "local-proj"}}}
		b := bbBuild{Builder: bbBuilder{Bucket: "try", Builder: "my-builder"}}
		if err := prov.RerunBuilds(t.Context(), ch, []bbBuild{b}, true, io.Discard); err == nil || !strings.Contains(err.Error(), "incomplete Buildbucket builder target") {
			t.Errorf("RerunBuilds() error = %v, want incomplete Buildbucket builder target", err)
		}
	})

	t.Run("formatBBCommand quotes empty and non-bareword shell args", func(t *testing.T) {
		got := formatBBCommand([]string{"add", "-cl", "https://example.com/c/r/+/1/1", "", "a`b", "c*d", "e\nf", "it's"})
		want := "bb add -cl https://example.com/c/r/+/1/1 '' 'a`b' 'c*d' 'e\nf' 'it'\\''s'"
		if got != want {
			t.Errorf("formatBBCommand() = %q, want %q", got, want)
		}
	})
}
