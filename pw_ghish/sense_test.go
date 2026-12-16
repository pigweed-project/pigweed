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
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net/http"
	"os"
	"path/filepath"
	"strings"
	"testing"

	"github.com/spf13/cobra"
)

func TestParseSenseTargetArg(t *testing.T) {
	cases := []struct {
		arg      string
		wantType string
		wantID   string
	}{
		{arg: "b/315378787", wantType: "bug", wantID: "315378787"},
		{arg: "pwbug.dev/315378787", wantType: "bug", wantID: "315378787"},
		{arg: "https://issues.pigweed.dev/issues/315378787", wantType: "bug", wantID: "315378787"},
		{arg: "315378787", wantType: "bug", wantID: "315378787"},
		{arg: "pwrev/472267", wantType: "cl", wantID: "472267"},
		{arg: "https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/472267", wantType: "cl", wantID: "472267"},
		{arg: "472267", wantType: "cl", wantID: "472267"},
		{arg: "#472267", wantType: "cl", wantID: "472267"},
		{arg: "Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e", wantType: "cl", wantID: "Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e"},
		{arg: "https://chat.google.com/room/AAAA1234/2MLjLSl3rqA/USphHaWk4jk?cls=10", wantType: "chat_thread", wantID: "AAAA1234/2MLjLSl3rqA"},
		{arg: "https://mail.google.com/chat/u/0/#chat/space/AAAA1234/2MLjLSl3rqA", wantType: "chat_thread", wantID: "AAAA1234/2MLjLSl3rqA"},
		{arg: "spaces/AAAA1234/threads/2MLjLSl3rqA", wantType: "chat_thread", wantID: "AAAA1234/2MLjLSl3rqA"},
	}

	for _, tc := range cases {
		gotType, gotID := ParseSenseTargetArg(tc.arg)
		if gotType != tc.wantType || gotID != tc.wantID {
			t.Errorf("ParseSenseTargetArg(%q) = (%q, %q), want (%q, %q)",
				tc.arg, gotType, gotID, tc.wantType, tc.wantID)
		}
	}
}

func TestSense_CrankChatThread(t *testing.T) {
	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	gitRunner.OnCommand("branch --show-current", "main\n")
	gitRunner.OnCommand("rev-list --left-right --count origin/main...HEAD", "0\t0\n")

	out, err := executeCommand(RootCmd, "sense", "--json", "https://chat.google.com/room/AAAA1234/2MLjLSl3rqA/USphHaWk4jk?cls=10")
	if err != nil {
		t.Fatalf("gh sense chat thread failed: %v\nOutput: %s", err, out)
	}

	var report SenseReport
	if err := json.Unmarshal([]byte(out), &report); err != nil {
		t.Fatalf("failed to parse SenseReport JSON: %v\nOutput: %s", err, out)
	}

	if report.Modality != "CRANK_CHAT_THREAD" {
		t.Errorf("Modality = %q, want CRANK_CHAT_THREAD", report.Modality)
	}
	if report.Target == nil {
		t.Fatal("expected Target to be populated")
	}
	if report.Target.TargetType != "chat_thread" ||
		report.Target.ChatSpaceID != "AAAA1234" ||
		report.Target.ChatThreadID != "2MLjLSl3rqA" ||
		report.Target.ChatMessageID != "USphHaWk4jk" {
		t.Errorf("unexpected Target chat fields: %+v", report.Target)
	}
}

func TestSense_DriveActiveCL_UnresolvedAndSelfDraftsAndFailingChecks(t *testing.T) {
	const cid = "Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e"
	server := NewMockGerritServer(t)
	server.OnDefaultChange(472267,
		WithChangeID(cid),
		WithSubject("pw_rpc: Fix channel packet framing"),
		WithCurrentPatchset(2),
		func(ch map[string]any) {
			ch["labels"] = map[string]any{
				"Commit-Queue": map[string]any{
					"all": []map[string]any{{"value": 1}},
				},
			}
		},
	)
	server.OnComments("*", map[string]any{
		"pw_rpc/channel.cc": []map[string]any{
			{
				"id":         "c1",
				"line":       88,
				"patch_set":  2,
				"unresolved": true,
				"author":     map[string]any{"email": "reviewer@example.com"},
				"message":    "Check buffer bounds before copying.",
			},
		},
	})
	server.OnDrafts("*", map[string]any{
		"pw_rpc/channel_test.cc": []map[string]any{
			{
				"id":         "d_self",
				"line":       42,
				"patch_set":  2,
				"unresolved": true,
				"message":    "Add negative test for zero-length packet here.",
			},
		},
	})
	server.OnSearchBuilds(
		FakeBuild("870001", "pigweed-linux-bazel", "FAILURE", WithBuildProject("pigweed"), WithBucket("try")),
		FakeBuild("870002", "pigweed-linux-gn", "STARTED", WithBuildProject("pigweed"), WithBucket("try")),
	)

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	gitRunner.OnCommand("branch --show-current", "b-315378787-fix-rpc\n")
	gitRunner.OnCommand("rev-parse HEAD", "rev2\n")
	gitRunner.OnCommand("log -1 --format=%B HEAD", "pw_rpc: Fix channel packet framing\n\nBug: b/315378787\nChange-Id: Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e\n")
	gitRunner.OnCommand("rev-list --left-right --count origin/main...HEAD", "25\t1\n")
	gitRunner.OnCommand("merge-tree --write-tree HEAD origin/main", "deadbeef1234567890\n")
	gitRunner.OnCommand("status --porcelain", "")

	out, err := executeCommand(RootCmd, "sense", "--json")
	if err != nil {
		t.Fatalf("gh sense --json failed: %v\nOutput: %s", err, out)
	}

	var report SenseReport
	if err := json.Unmarshal([]byte(out), &report); err != nil {
		t.Fatalf("failed to parse SenseReport JSON: %v\nOutput: %s", err, out)
	}

	if report.Modality != "DRIVE_ACTIVE_CL" {
		t.Errorf("Modality = %q, want DRIVE_ACTIVE_CL", report.Modality)
	}
	if !report.Git.IsStale || report.Git.CommitsBehind != 25 {
		t.Errorf("expected Git.IsStale=true and CommitsBehind=25, got %+v", report.Git)
	}
	if report.Git.RebaseVerdict != "REBASE_RECOMMENDED" {
		t.Errorf("expected RebaseVerdict=REBASE_RECOMMENDED when merge-tree is clean and a check failed, got %q", report.Git.RebaseVerdict)
	}
	// When checks are passing/pending with zero failures, computeRebaseVerdict must return REBASE_SKIP_KEEP_CQ
	if v, _ := computeRebaseVerdict(report.Git, &SenseCLState{Status: "NEW", Mergeable: true, PassingChecksCount: 10}); v != "REBASE_SKIP_KEEP_CQ" {
		t.Errorf("expected computeRebaseVerdict=REBASE_SKIP_KEEP_CQ when checks are green, got %q", v)
	}
	if report.ActiveCL == nil {
		t.Fatal("expected ActiveCL to be populated")
	}
	if !report.ActiveCL.HeadUploadedToGerrit {
		t.Errorf("expected HeadUploadedToGerrit=true when HEAD matches Gerrit revision")
	}
	if len(report.ActiveCL.ExternalUnresolvedThreads) != 1 {
		t.Errorf("expected 1 external unresolved thread, got %d", len(report.ActiveCL.ExternalUnresolvedThreads))
	}
	if len(report.ActiveCL.AuthorSelfDrafts) != 1 {
		t.Errorf("expected 1 author self-draft note, got %d", len(report.ActiveCL.AuthorSelfDrafts))
	}
	if len(report.ActiveCL.FailingChecks) != 1 || report.ActiveCL.FailingChecks[0].Name != "pigweed-linux-bazel" {
		t.Errorf("expected failing check pigweed-linux-bazel, got %+v", report.ActiveCL.FailingChecks)
	}
	if report.ActiveCL.PendingChecksCount != 1 {
		t.Errorf("expected PendingChecksCount=1, got %d", report.ActiveCL.PendingChecksCount)
	}

	// Verify default output (without --json) is compact human/LLM directive text, not raw JSON.
	outCompact, err := executeCommand(RootCmd, "sense")
	if err != nil {
		t.Fatalf("gh sense compact failed: %v", err)
	}
	if strings.HasPrefix(strings.TrimSpace(outCompact), "{") {
		t.Errorf("expected default gh sense output to be compact text, got JSON:\n%s", outCompact)
	}
	for _, want := range []string{
		"Modality: DRIVE_ACTIVE_CL",
		"Rebase:   REBASE_RECOMMENDED",
		"Unresolved Threads (1):",
		"Author Self-Drafts (1):",
	} {
		if !strings.Contains(outCompact, want) {
			t.Errorf("expected compact output to contain %q, got:\n%s", want, outCompact)
		}
	}
}

func TestSense_CrankBug_WithParkedWorktree_AndComments(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)
	srv.SeedIssue(&BuganizerIssue{
		IssueID: 315378787,
		State: BuganizerState{
			Status:   "ASSIGNED",
			Priority: "P1",
			Title:    "pw_rpc: Fix channel packet framing",
		},
	}, "Issue description.")

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	gitRunner.OnCommand("branch --show-current", "main\n")
	gitRunner.OnCommand("rev-list --left-right --count origin/main...HEAD", "0\t0\n")

	mockWT := &mockWorkspaceIntegration{
		enabled: true,
		issueStatuses: map[int64]WorkspaceIssueStatus{
			315378787: {
				ProjectName: "b-315378787-fix-rpc",
				Residency:   "PARKED",
				Branch:      "b-315378787-fix-rpc",
				SymlinkPath: "/tmp/projects/b-315378787-fix-rpc",
			},
		},
	}
	prevWT := RegisteredWorkspaceIntegration
	RegisteredWorkspaceIntegration = mockWT
	defer func() { RegisteredWorkspaceIntegration = prevWT }()

	out, err := executeCommand(RootCmd, "sense", "--json", "b/315378787")
	if err != nil {
		t.Fatalf("gh sense --json b/315378787 failed: %v\nOutput: %s", err, out)
	}

	var report SenseReport
	if err := json.Unmarshal([]byte(out), &report); err != nil {
		t.Fatalf("failed to parse SenseReport JSON: %v\nOutput: %s", err, out)
	}

	if report.Modality != "CRANK_BUG" {
		t.Errorf("Modality = %q, want CRANK_BUG", report.Modality)
	}
	if report.Target == nil || report.Target.Issue == nil || report.Target.Issue.Number != 315378787 {
		t.Fatalf("expected Target.Issue #315378787, got %+v", report.Target)
	}
	if report.Target.ExistingWorktree == nil || report.Target.ExistingWorktree.Residency != "PARKED" {
		t.Errorf("expected Target.ExistingWorktree to report PARKED project, got %+v", report.Target.ExistingWorktree)
	}
}

func TestSense_AdoptCL_And_StatusCard(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(472267,
		WithChangeID("Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e"),
		WithSubject("pw_string: Add InlineString constructor"),
	)
	server.OnComments("*", nil)
	server.OnDrafts("*", nil)

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	gitRunner.OnCommand("branch --show-current", "main\n")
	gitRunner.OnCommand("rev-list --left-right --count origin/main...HEAD", "0\t0\n")

	out, err := executeCommand(RootCmd, "sense", "pwrev/472267")
	if err != nil {
		t.Fatalf("gh sense pwrev/472267 failed: %v\nOutput: %s", err, out)
	}

	for _, want := range []string{
		"Modality: ADOPT_CL",
		"pw_string: Add InlineString constructor",
		"Target:   type=cl  id=472267",
	} {
		if !strings.Contains(out, want) {
			t.Errorf("expected status card to contain %q, got:\n%s", want, out)
		}
	}

	// When the target CL is already checked out on the current branch, `gh sense <cl>`
	// should classify as DRIVE_ACTIVE_CL rather than prompting to check it out again,
	// and deduplicate Target.CL (storing only in ActiveCL).
	gitRunner.OnCommand("branch --show-current", "inline-string-ctor\n")
	gitRunner.OnCommand("log -1 --format=%B HEAD", "pw_string: Add InlineString constructor\n\nChange-Id: Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e\n")
	gitRunner.OnCommand("rev-list --left-right --count origin/main...HEAD", "0\t1\n")

	outCheckedOut, err := executeCommand(RootCmd, "sense", "pwrev/472267", "--json")
	if err != nil {
		t.Fatalf("gh sense pwrev/472267 --json failed: %v\nOutput: %s", err, outCheckedOut)
	}
	var repCheckedOut SenseReport
	if err := json.Unmarshal([]byte(outCheckedOut), &repCheckedOut); err != nil {
		t.Fatalf("failed to parse SenseReport JSON: %v", err)
	}
	if repCheckedOut.Modality != "DRIVE_ACTIVE_CL" {
		t.Errorf("Modality = %q, want DRIVE_ACTIVE_CL when target CL is already checked out", repCheckedOut.Modality)
	}
	if repCheckedOut.Target != nil && repCheckedOut.Target.CL != nil {
		t.Errorf("expected Target.CL to be deduplicated (nil) when identical to ActiveCL")
	}
}

func TestSense_ResumeConflict_UploadWIP_And_UnmanagedWorktrees(t *testing.T) {
	tmpDir := t.TempDir()
	gitDir := filepath.Join(tmpDir, ".git")
	if err := os.MkdirAll(filepath.Join(gitDir, "rebase-merge"), 0755); err != nil {
		t.Fatal(err)
	}

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	MockCWD = tmpDir
	gitRunner.OnCommand("branch --show-current", "feature-rebase\n")
	gitRunner.OnCommand("rev-parse --git-dir", gitDir+"\n")

	// 1. Rebase in progress -> RESUME_CONFLICT_RESOLUTION
	outRebase, err := executeCommand(RootCmd, "sense", "--json")
	if err != nil {
		t.Fatalf("gh sense failed: %v", err)
	}
	var repRebase SenseReport
	if err := json.Unmarshal([]byte(outRebase), &repRebase); err != nil {
		t.Fatal(err)
	}
	if repRebase.Modality != "RESUME_CONFLICT_RESOLUTION" {
		t.Errorf("Modality = %q, want RESUME_CONFLICT_RESOLUTION", repRebase.Modality)
	}

	// Remove rebase-merge and test UPLOAD_LOCAL_WIP
	_ = os.RemoveAll(filepath.Join(gitDir, "rebase-merge"))
	gitRunner.OnCommand("status --porcelain", " M pw_string/string.cc\n")
	gitRunner.OnCommand("rev-list --left-right --count origin/main...HEAD", "0\t0\n")

	outWIP, err := executeCommand(RootCmd, "sense", "--json")
	if err != nil {
		t.Fatalf("gh sense failed: %v", err)
	}
	var repWIP SenseReport
	if err := json.Unmarshal([]byte(outWIP), &repWIP); err != nil {
		t.Fatal(err)
	}
	if repWIP.Modality != "UPLOAD_LOCAL_WIP" {
		t.Errorf("Modality = %q, want UPLOAD_LOCAL_WIP", repWIP.Modality)
	}

	// Clean tree on main with multiple unmanaged git worktrees.
	gitRunner.OnCommand("status --porcelain", "")
	gitRunner.OnCommand("branch --show-current", "main\n")
	gitRunner.OnCommand("worktree list --porcelain", "worktree /repo/main\nHEAD abc\nbranch refs/heads/main\n\nworktree /repo/wt2\nHEAD def\nbranch refs/heads/wt2\n")

	outClean, err := executeCommand(RootCmd, "sense", "--json")
	if err != nil {
		t.Fatalf("gh sense failed: %v", err)
	}
	var repClean SenseReport
	if err := json.Unmarshal([]byte(outClean), &repClean); err != nil {
		t.Fatal(err)
	}
	if !repClean.Worktree.IsUnmanagedGitWorktree || len(repClean.Worktree.GitWorktrees) != 2 {
		t.Errorf("expected IsUnmanagedGitWorktree=true with 2 git worktrees, got %+v", repClean.Worktree)
	}
}

func TestCanSafelyPrepareWorktree_NonClobberingSafetyGates(t *testing.T) {
	defaultTarget := &SenseTargetState{
		TargetType:   "bug",
		NormalizedID: "315378787",
		Issue: &SenseIssueInfo{
			Number: 315378787,
			Title:  "pw_rpc: Fix channel packet framing",
		},
	}

	// Gate 1: Dirty working tree -> BLOCKED
	t.Run("Gate1_DirtyTree", func(t *testing.T) {
		status, reason := CanSafelyPrepareWorktree(
			SenseGitState{Branch: "main", IsDirty: true, DirtyFilesCount: 2},
			nil,
			defaultTarget,
			"/repo",
			nil,
		)
		if status != "BLOCKED" || !strings.Contains(reason, "GATE_1_DIRTY_TREE") {
			t.Errorf("expected BLOCKED with GATE_1_DIRTY_TREE, got status=%q reason=%q", status, reason)
		}
	})

	// Gate 2: Rebase in progress -> BLOCKED
	t.Run("Gate2_RebaseInProgress", func(t *testing.T) {
		status, reason := CanSafelyPrepareWorktree(
			SenseGitState{Branch: "feature", RebaseInProgress: true},
			nil,
			defaultTarget,
			"/repo",
			nil,
		)
		if status != "BLOCKED" || !strings.Contains(reason, "GATE_2_GIT_OP_IN_PROGRESS") {
			t.Errorf("expected BLOCKED with GATE_2_GIT_OP_IN_PROGRESS, got status=%q reason=%q", status, reason)
		}
	})

	// Gate 3a: Unpushed local commit without Change-Id -> BLOCKED
	t.Run("Gate3_UnuploadedLocalCommits", func(t *testing.T) {
		status, reason := CanSafelyPrepareWorktree(
			SenseGitState{Branch: "local-wip", CommitsAhead: 1},
			nil,
			defaultTarget,
			"/repo",
			nil,
		)
		if status != "BLOCKED" || !strings.Contains(reason, "GATE_3_UNPUSHED_COMMITS") {
			t.Errorf("expected BLOCKED with GATE_3_UNPUSHED_COMMITS, got status=%q reason=%q", status, reason)
		}
	})

	// Gate 3b: Active open CL -> BLOCKED
	t.Run("Gate3_ActiveOpenCL", func(t *testing.T) {
		status, reason := CanSafelyPrepareWorktree(
			SenseGitState{Branch: "open-cl-branch", CommitsAhead: 1, ChangeID: "I12345"},
			&SenseCLState{Number: 498000, Status: "NEW", Subject: "pw_foo: WIP change", HeadUploadedToGerrit: true},
			defaultTarget,
			"/repo",
			nil,
		)
		if status != "BLOCKED" || !strings.Contains(reason, "GATE_3_ACTIVE_OPEN_CL") {
			t.Errorf("expected BLOCKED with GATE_3_ACTIVE_OPEN_CL, got status=%q reason=%q", status, reason)
		}
	})

	// Gate 3c: Merged CL, but local HEAD was amended after merge (not in Gerrit revisions) -> BLOCKED
	t.Run("Gate3_MergedCL_LocalCommitNotUploaded", func(t *testing.T) {
		status, reason := CanSafelyPrepareWorktree(
			SenseGitState{Branch: "merged-cl-branch", CommitsAhead: 1, HeadSHA: "unpushed_amend_sha", ChangeID: "I12345"},
			&SenseCLState{Number: 498000, Status: "MERGED", Subject: "pw_foo: Merged change", HeadUploadedToGerrit: false},
			defaultTarget,
			"/repo",
			nil,
		)
		if status != "BLOCKED" || !strings.Contains(reason, "GATE_3_LOCAL_SHA_NOT_UPLOADED") {
			t.Errorf("expected BLOCKED with GATE_3_LOCAL_SHA_NOT_UPLOADED, got status=%q reason=%q", status, reason)
		}
	})

	// Gate 5: Target already tracked in another worktree -> BLOCKED
	t.Run("Gate5_TrackedInOtherWorktree", func(t *testing.T) {
		targetOtherWT := &SenseTargetState{
			TargetType:   "bug",
			NormalizedID: "315378787",
			ExistingWorktree: &WorkspaceProjectMatch{
				Project:     "b-315378787-fix-rpc",
				Residency:   "ACTIVE",
				SymlinkPath: "/repo/wt-other",
			},
		}
		status, reason := CanSafelyPrepareWorktree(
			SenseGitState{Branch: "main", CommitsAhead: 0},
			nil,
			targetOtherWT,
			"/repo/wt-current",
			nil,
		)
		if status != "BLOCKED" || !strings.Contains(reason, "GATE_5_OTHER_WORKTREE") {
			t.Errorf("expected BLOCKED with GATE_5_OTHER_WORKTREE, got status=%q reason=%q", status, reason)
		}
	})

	// Allowed Case A: Clean on main (0 commits ahead) -> READY
	t.Run("Safe_CleanOnMain", func(t *testing.T) {
		status, reason := CanSafelyPrepareWorktree(
			SenseGitState{Branch: "main", CommitsAhead: 0},
			nil,
			defaultTarget,
			"/repo",
			nil,
		)
		if status != "READY" || reason != "" {
			t.Errorf("expected READY on clean main, got status=%q reason=%q", status, reason)
		}
	})

	// Allowed Case B: Clean on MERGED CL branch where local HEAD SHA is verified in Gerrit revisions -> READY
	t.Run("Safe_MergedCLWithVerifiedUploadedSHA", func(t *testing.T) {
		status, reason := CanSafelyPrepareWorktree(
			SenseGitState{Branch: "merged-cl-branch", CommitsAhead: 1, HeadSHA: "verified_patchset_sha", ChangeID: "I12345"},
			&SenseCLState{Number: 498000, Status: "MERGED", Subject: "pw_foo: Merged change", HeadUploadedToGerrit: true},
			defaultTarget,
			"/repo",
			nil,
		)
		if status != "READY" || reason != "" {
			t.Errorf("expected READY on verified MERGED CL branch, got status=%q reason=%q", status, reason)
		}
	})

	// Gate 7a: Closed bug target -> BLOCKED
	t.Run("Gate7_ClosedBugTarget", func(t *testing.T) {
		closedBug := &SenseTargetState{
			TargetType:   "bug",
			NormalizedID: "571616997",
			Issue:        &SenseIssueInfo{Number: 571616997, State: "CLOSED", Title: "Already fixed"},
		}
		status, reason := CanSafelyPrepareWorktree(
			SenseGitState{Branch: "main", CommitsAhead: 0},
			nil,
			closedBug,
			"/repo",
			nil,
		)
		if status != "BLOCKED" || !strings.Contains(reason, "GATE_7_BUG_ALREADY_CLOSED") {
			t.Errorf("expected BLOCKED with GATE_7_BUG_ALREADY_CLOSED, got status=%q reason=%q", status, reason)
		}
	})
}

func TestClassifySenseModality_BugAndTargetEdgeCases(t *testing.T) {
	// 1. Closed bug recommends punting rather than creating a duplicate CL
	mod, conf, summary, steps, gates := classifyTestSenseModality(
		SenseGitState{Branch: "main"},
		SenseWorktreeState{},
		nil,
		&SenseTargetState{
			TargetType:   "bug",
			NormalizedID: "571616997",
			Issue:        &SenseIssueInfo{Number: 571616997, State: "CLOSED", Title: "pw_build: iOS"},
		},
		SenseUserState{},
		0,
	)
	if mod != "CRANK_BUG" || conf != "HIGH" || !strings.Contains(summary, "already CLOSED") {
		t.Errorf("unexpected closed bug classification: mod=%s conf=%s summary=%s", mod, conf, summary)
	}
	if len(gates) == 0 || gates[0] != "GATE_7_BUG_ALREADY_CLOSED" || len(steps) == 0 || !strings.Contains(steps[0], "already CLOSED") {
		t.Errorf("expected GATE_7_BUG_ALREADY_CLOSED and punt step, got gates=%v steps=%v", gates, steps)
	}

	// 2. Open bug when already on the bug's active open CL routes directly to DRIVE_ACTIVE_CL
	activeBugCL := &SenseCLState{
		Number:             498953,
		Status:             "NEW",
		Subject:            "pw_async2: Make Sender const",
		PassingChecksCount: 42,
		ChecksSummary:      "42 passing",
	}
	mod2, _, _, _, _ := classifyTestSenseModality(
		SenseGitState{Branch: "b-469150426", CommitsAhead: 1, BugID: "b/469150426"},
		SenseWorktreeState{},
		activeBugCL,
		&SenseTargetState{
			TargetType:   "bug",
			NormalizedID: "469150426",
			Issue: &SenseIssueInfo{
				Number: 469150426,
				State:  "OPEN",
				Title:  "Make Sender const",
				RelatedCLs: []SenseRelatedCL{
					{Number: 498953, Status: "NEW", Subject: "pw_async2: Make Sender const"},
				},
			},
		},
		SenseUserState{},
		0,
	)
	if mod2 != "DRIVE_ACTIVE_CL" {
		t.Errorf("expected DRIVE_ACTIVE_CL when already on the bug's open CL, got %s", mod2)
	}

	// 3. Non-existent CL target sets LOW confidence and GATE_7_TARGET_NOT_FOUND
	mod3, conf3, _, _, gates3 := classifyTestSenseModality(
		SenseGitState{Branch: "main"},
		SenseWorktreeState{},
		nil,
		&SenseTargetState{
			TargetType:   "cl",
			NormalizedID: "999999999",
			NotFound:     true,
		},
		SenseUserState{},
		0,
	)
	if mod3 != "ADOPT_CL" || conf3 != "LOW" || len(gates3) == 0 || gates3[0] != "GATE_7_TARGET_NOT_FOUND" {
		t.Errorf("expected LOW confidence and GATE_7_TARGET_NOT_FOUND for missing CL, got mod=%s conf=%s gates=%v", mod3, conf3, gates3)
	}

	// 4. Only recommend pushing or marking ready when the CL belongs to the current user
	me := SenseUserState{UserLogin: "me", UserEmail: "me@example.com"}
	bug := func(owner string) *SenseTargetState {
		return &SenseTargetState{TargetType: "bug", NormalizedID: "315378787", Issue: &SenseIssueInfo{
			Number: 315378787, State: "OPEN", RelatedCLs: []SenseRelatedCL{{Number: 472267, Status: "NEW", Owner: owner}},
		}}
	}
	cl := func(owner string) *SenseCLState { return &SenseCLState{Number: 472267, Status: "NEW", Owner: owner} }
	main, dirty := SenseGitState{Branch: "main"}, SenseGitState{Branch: "f", IsDirty: true}
	pending := &SenseCLState{Number: 472267, Status: "NEW", Owner: "other@example.com", IsWIP: true, PendingChecksCount: 1}
	for _, tc := range []struct {
		name     string
		git      SenseGitState
		activeCL *SenseCLState
		target   *SenseTargetState
		user     SenseUserState
		wantPush bool
	}{
		{"BugOwnCL", main, nil, bug("me@example.com"), me, true},
		{"BugOtherThenOwnCL", main, nil, &SenseTargetState{TargetType: "bug", NormalizedID: "315378787", Issue: &SenseIssueInfo{
			Number: 315378787, State: "OPEN", RelatedCLs: []SenseRelatedCL{{Number: 111, Status: "NEW", Owner: "other@example.com"}, {Number: 472267, Status: "NEW", Owner: "me@example.com"}},
		}}, me, true},
		{"BugOtherCL", main, nil, bug("other@example.com"), me, false},
		{"BugUnknownOwner", main, nil, bug(""), me, false},
		{"TargetOwnCL", main, nil, &SenseTargetState{TargetType: "cl", NormalizedID: "472267", CL: cl("me@example.com")}, me, true},
		{"TargetOtherCL", main, nil, &SenseTargetState{TargetType: "cl", NormalizedID: "472267", CL: cl("other@example.com")}, me, false},
		{"ActiveOwnCL", dirty, cl("me@example.com"), nil, me, true},
		{"ActiveOwnUsername", dirty, cl("me"), nil, me, true},
		{"ActiveOtherCL", dirty, cl("other@example.com"), nil, me, false},
		{"ActiveOtherPendingChecks", main, pending, nil, me, false},
		{"OtherDomainSameLocal", dirty, cl("me@other.example"), nil, me, false},
		{"ActiveUnknownUser", dirty, cl("me@example.com"), nil, SenseUserState{}, false},
		{"ActiveOwnAccountOtherEmail", dirty, &SenseCLState{Number: 472267, Status: "NEW", Owner: "me@chromium.org", OwnerID: 7}, nil, SenseUserState{UserEmail: "me@example.com", UserAccountID: 7}, true},
	} {
		t.Run(tc.name, func(t *testing.T) {
			_, _, _, steps, _ := classifyTestSenseModality(tc.git, SenseWorktreeState{}, tc.activeCL, tc.target, tc.user, 0)
			all := strings.Join(steps, "\n")
			if gotPush := strings.Contains(all, "pr push"); gotPush != tc.wantPush {
				t.Errorf("suggests push = %v, want %v; steps=%v", gotPush, tc.wantPush, steps)
			}
			if !tc.wantPush && (strings.Contains(all, "pr ready") || strings.Contains(all, "pr checkout") || strings.Contains(all, "wt use") || !strings.Contains(all, "./gh pr view 472267 --comments")) {
				t.Errorf("expected only the review step, got steps=%v", steps)
			}
		})
	}
}

func TestSense_MultiProjectAndShortlinkNeutrality(t *testing.T) {
	defer SetCustomShortlinks(nil)

	// 1. Built-in Fuchsia shortlinks work in ParseSenseTargetArg.
	for _, arg := range []string{"fxrev/888777", "fxr/888777", "https://fuchsia-review.googlesource.com/c/fuchsia/+/888777"} {
		targetType, normID := ParseSenseTargetArg(arg)
		if targetType != "cl" || normID != "888777" {
			t.Errorf("ParseSenseTargetArg(%q) = (%q, %q), want (cl, 888777)", arg, targetType, normID)
		}
	}

	// 2. Custom .ghish.toml shortlinks work in ParseSenseTargetArg.
	SetCustomShortlinks(map[string]string{
		"customrev/": "https://custom-review.googlesource.com",
	})
	targetType, normID := ParseSenseTargetArg("customrev/424242")
	if targetType != "cl" || normID != "424242" {
		t.Errorf("ParseSenseTargetArg(customrev/424242) = (%q, %q), want (cl, 424242)", targetType, normID)
	}

	// 3. Running `gh sense` with custom TOML remote/branch uses upstream/trunk.
	server := NewMockGerritServer(t)
	server.OnAccountSelf(1001)
	server.OnDefaultChange(888777,
		WithProjectName("fuchsia"),
		WithBranch("trunk"),
		WithChangeID("Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e"),
		WithSubject("[zircon] Fix handle table race"),
		func(ch map[string]any) {
			ch["owner"] = AccountInfo{Name: "Fuchsia Author", Email: "author@fuchsia.dev"}
		},
	)
	server.OnComments("*", nil)
	server.OnDrafts("*", nil)

	repoDir := t.TempDir()
	if err := os.WriteFile(filepath.Join(repoDir, ".ghish.toml"), []byte("[gerrit]\nremote = \"upstream\"\ndefault_branch = \"trunk\"\n"), 0o644); err != nil {
		t.Fatalf("WriteFile(.ghish.toml): %v", err)
	}
	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	MockCWD = repoDir
	gitRunner.OnCommand("branch --show-current", "b-987654-handle-race\n")
	gitRunner.OnCommand("rev-parse HEAD", "rev1\n")
	gitRunner.OnCommand("rev-list --left-right --count upstream/trunk...HEAD", "25\t1\n")
	gitRunner.OnCommand("merge-tree --write-tree HEAD upstream/trunk", "deadbeef1234567890\n")
	gitRunner.OnCommand("log -1 --format=%B HEAD", "[zircon] Fix handle table race\n\nBug: 987654\nChange-Id: Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e\n")
	gitRunner.OnCommand("status --porcelain", "")

	outJSON, err := executeCommand(RootCmd, "sense", "--json")
	if err != nil {
		t.Fatalf("gh sense --json failed: %v\nOutput: %s", err, outJSON)
	}
	var report SenseReport
	if err := json.Unmarshal([]byte(outJSON), &report); err != nil {
		t.Fatalf("failed to parse SenseReport JSON: %v\nOutput: %s", err, outJSON)
	}
	if report.Git.BaseRef != "upstream/trunk" {
		t.Errorf("expected BaseRef=upstream/trunk, got %q", report.Git.BaseRef)
	}
	if !report.Git.IsStale || report.Git.CommitsBehind != 25 || report.Git.BugID != "b/987654" {
		t.Errorf("expected IsStale=true, CommitsBehind=25, BugID=b/987654 against upstream/trunk, got %+v", report.Git)
	}
	card := FormatSenseStatusCard(&report)
	if !strings.Contains(card, "upstream/trunk") || !strings.Contains(card, "888777") {
		t.Errorf("expected status card to reference upstream/trunk and 888777, got:\n%s", card)
	}
	if strings.Contains(card, "origin/main") || strings.Contains(card, "pwrev/") {
		t.Errorf("expected status card not to contain hardcoded origin/main or pwrev/, got:\n%s", card)
	}
}

func TestSense_NoSilentFailures(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnAccountSelf(1001)
	server.OnJSON("GET", "/changes/*", http.StatusInternalServerError, map[string]string{
		"error": "internal Gerrit storage error",
	})

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	gitRunner.OnCommand("branch --show-current", "main\n")
	gitRunner.OnCommand("rev-parse HEAD", "deadbeef\n")
	gitRunner.OnCommand("rev-list --left-right --count origin/main...HEAD", "0\t0\n")

	// 1. HTTP 500 on target CL sets FetchError and Warnings (NOT NotFound: true).
	outJSON, err := executeCommand(RootCmd, "sense", "--json", "pwrev/555666")
	if err != nil {
		t.Fatalf("gh sense --json pwrev/555666 failed: %v\nOutput: %s", err, outJSON)
	}
	var report SenseReport
	if err := json.Unmarshal([]byte(outJSON), &report); err != nil {
		t.Fatalf("failed to parse SenseReport JSON: %v\nOutput: %s", err, outJSON)
	}
	if report.Target == nil {
		t.Fatalf("expected non-nil Target")
	}
	if report.Target.NotFound {
		t.Errorf("expected Target.NotFound=false on HTTP 500 error")
	}
	if report.Target.FetchError == "" {
		t.Errorf("expected non-empty Target.FetchError on HTTP 500 error")
	}
	if len(report.Warnings) == 0 {
		t.Errorf("expected warning for Gerrit 500 error, got %v", report.Warnings)
	}
	card := FormatSenseStatusCard(&report)
	if !strings.Contains(card, "Warnings:") || !strings.Contains(card, "Failed to fetch Gerrit CL 555666") {
		t.Errorf("expected status card to display Warnings and Failed to fetch Gerrit CL 555666, got:\n%s", card)
	}
}

func TestCanSafelyPrepareWorktree_SymlinkVsPhysicalPath(t *testing.T) {
	tmpDir := t.TempDir()
	physSlot := filepath.Join(tmpDir, "slots", "pw-01")
	projDir := filepath.Join(tmpDir, "projects")
	if err := os.MkdirAll(physSlot, 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.MkdirAll(projDir, 0o755); err != nil {
		t.Fatal(err)
	}
	symlinkPath := filepath.Join(projDir, "my-proj")
	if err := os.Symlink(physSlot, symlinkPath); err != nil {
		t.Fatal(err)
	}

	target := &SenseTargetState{
		TargetType:   "bug",
		NormalizedID: "315378787",
		ExistingWorktree: &WorkspaceProjectMatch{
			Project:     "my-proj",
			Residency:   "MOUNTED",
			SymlinkPath: symlinkPath,
		},
	}
	gitWTs := []SenseGitWorktreeEntry{
		{Path: physSlot, Branch: "b-315378787"},
	}

	// Navigating via symlinkPath must recognize physSlot in gitWTs as the same worktree (READY, not GATE_5_OTHER_GIT_WORKTREE).
	status, reason := CanSafelyPrepareWorktree(
		SenseGitState{Branch: "main", CommitsAhead: 0},
		nil,
		target,
		symlinkPath,
		gitWTs,
	)
	if status != "READY" {
		t.Errorf("expected READY when cwd is symlinkPath and wt.Path is physSlot, got status=%q reason=%q", status, reason)
	}

	// Navigating via physSlot must recognize symlinkPath in target.ExistingWorktree as the same worktree (READY, not GATE_5_OTHER_WORKTREE).
	status2, reason2 := CanSafelyPrepareWorktree(
		SenseGitState{Branch: "main", CommitsAhead: 0},
		nil,
		target,
		physSlot,
		gitWTs,
	)
	if status2 != "READY" {
		t.Errorf("expected READY when cwd is physSlot and ExistingWorktree.SymlinkPath is symlinkPath, got status=%q reason=%q", status2, reason2)
	}
}

func TestSense_NoWorktreePoolAssumptionsWhenUnmanaged(t *testing.T) {
	dirtyGit := SenseGitState{Branch: "feature", IsDirty: true, DirtyFilesCount: 1}
	bugTarget := &SenseTargetState{
		TargetType:   "bug",
		NormalizedID: "315378787",
		Issue:        &SenseIssueInfo{Number: 315378787, State: "OPEN", Title: "Fix bug"},
	}

	// 1. Standard Git repo (no ./gh wt pool configured) should NOT recommend `./gh wt use` or print `project=(unmanaged)`.
	_, _, _, stepsUnmanaged, _ := classifyTestSenseModality(dirtyGit, SenseWorktreeState{}, nil, bugTarget, SenseUserState{}, 0)
	if len(stepsUnmanaged) == 0 || strings.Contains(stepsUnmanaged[0], "gh wt use") {
		t.Errorf("expected standard Git checkout not to recommend `./gh wt use`, got steps=%v", stepsUnmanaged)
	}
	cardUnmanaged := FormatSenseStatusCard(&SenseReport{
		Modality:   "CRANK_BUG",
		Confidence: "HIGH",
		Summary:    "Bug",
		Git:        dirtyGit,
		Worktree:   SenseWorktreeState{},
	})
	if strings.Contains(cardUnmanaged, "project=(unmanaged)") || strings.Contains(cardUnmanaged, "slot=-") {
		t.Errorf("expected standard Git checkout status card not to print project=(unmanaged) or slot=-, got:\n%s", cardUnmanaged)
	}

	// 2. Pool-managed checkout (`TotalSlots > 0`) SHOULD recommend `./gh wt use` and print `Worktree: project=...`.
	poolWT := SenseWorktreeState{CurrentProject: "my-proj", CurrentSlot: "slot-1", TotalSlots: 2}
	_, _, _, stepsManaged, _ := classifyTestSenseModality(dirtyGit, poolWT, nil, bugTarget, SenseUserState{}, 0)
	if len(stepsManaged) == 0 || !strings.Contains(stepsManaged[0], "gh wt use") {
		t.Errorf("expected pool-managed checkout to recommend `./gh wt use`, got steps=%v", stepsManaged)
	}
	cardManaged := FormatSenseStatusCard(&SenseReport{
		Modality:   "CRANK_BUG",
		Confidence: "HIGH",
		Summary:    "Bug",
		Git:        dirtyGit,
		Worktree:   poolWT,
	})
	if !strings.Contains(cardManaged, "Worktree: project=my-proj  slot=slot-1") {
		t.Errorf("expected pool-managed status card to print project and slot, got:\n%s", cardManaged)
	}
}

func TestSenseCandidateIssues_ScopedToProjectComponent(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)
	for id, comp := range map[FlexInt64]FlexInt64{1: 1194524, 2: 1363195} {
		srv.SeedIssue(&BuganizerIssue{IssueID: id, State: BuganizerState{
			Status: "ASSIGNED", ComponentID: comp, Assignee: &BuganizerUser{EmailAddress: "dev@google.com"},
		}}, "")
	}
	gitRunner := NewMockGit(t).OnCommand("config --get user.email", "dev@google.com\n")
	for _, tc := range []struct {
		component int64
		want      int
	}{{component: 1194524, want: 1}, {component: 0, want: 2}} {
		pcfg := DefaultProjectConfig()
		pcfg.Issue.DefaultComponent = tc.component
		cfg := &Config{Git: gitRunner, ProjectConfig: pcfg}
		if got := senseCandidateIssues(t.Context(), nil, cfg, pcfg, "", &senseWarnCollector{}); len(got) != tc.want {
			t.Errorf("default_component=%d: got %d candidate issues %+v, want %d", tc.component, len(got), got, tc.want)
		}
	}

	// When activeCL is MERGED and HEAD has Bug: b/1, issue #1 is filtered out of candidate_issues while #2 remains
	cid := "Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e"
	server := NewMockGerritServer(t)
	server.OnDefaultChange(100, WithChangeID(cid), WithStatus("MERGED"))
	gitRunner.WithCommit("pw_foo: Fix\n\nBug: b/1\nChange-Id: "+cid+"\n").
		OnCommand("rev-list --left-right --count origin/main...HEAD", "0\t1\n")
	if rep, err := BuildSenseReport(t.Context(), nil, "", false); err != nil || len(rep.CandidateIssues) != 1 || rep.CandidateIssues[0].Number != 2 {
		t.Errorf("merged CL candidate issues = %+v (err=%v), want only issue #2", rep.CandidateIssues, err)
	}
}

func TestFormatSenseStatusCard_BoundsIssueCommentsAndCandidates(t *testing.T) {
	report := &SenseReport{
		Modality:   "CRANK_BUG",
		Confidence: "HIGH",
		Summary:    "Bug b/567763970 needs implementation.",
		Git:        SenseGitState{Branch: "main"},
		Target: &SenseTargetState{
			TargetType:   "bug",
			NormalizedID: "567763970",
			Issue: &SenseIssueInfo{
				Number:   567763970,
				Title:    "Bound sense context",
				State:    "OPEN",
				Priority: "P2",
				Comments: []SenseIssueComment{
					{Number: 2, Author: "a@google.com", CreatedAt: "2026-10-01", Message: "Earliest comment #2 should be omitted"},
					{Number: 3, Author: "b@google.com", CreatedAt: "2026-10-02", Message: "Second earliest comment #3 should be omitted"},
					{Number: 4, Author: "c@google.com", CreatedAt: "2026-10-03", Message: "Kept comment #4"},
					{Number: 5, Author: "d@google.com", CreatedAt: "2026-10-04", Message: "Commit landed.\n<details><summary>Expand for full commit details</summary>\n45 lines of verbose gitwatcher bloat\n</details>"},
					{Number: 6, Author: "e@google.com", CreatedAt: "2026-10-05", Message: "Kept comment #6"},
					{Number: 7, Author: "f@google.com", CreatedAt: "2026-10-06", Message: strings.Repeat("Long comment text ", 10)},
					{Number: 8, Author: "g@google.com", CreatedAt: "2026-10-07", Message: "Latest comment #8"},
				},
			},
		},
		CandidateIssues: []SenseIssueSummary{
			{Number: 1001, Priority: "P1", Title: "Candidate 1"},
			{Number: 1002, Priority: "P1", Title: "Candidate 2"},
			{Number: 1003, Priority: "P2", Title: "Candidate 3"},
			{Number: 1004, Priority: "P2", Title: "Candidate 4"},
			{Number: 1005, Priority: "P2", Title: "Candidate 5"},
			{Number: 1006, Priority: "P3", Title: "Candidate 6 omitted"},
			{Number: 1007, Priority: "P3", Title: "Candidate 7 omitted"},
		},
	}

	card := FormatSenseStatusCard(report)

	for _, want := range []string{
		"Verdict:  ● CRANK_BUG (Confidence: HIGH)",
		"Comments (7):",
		"  ... +2 earlier comments (use 'gh issue view 567763970 --comments' to view)",
		"#4 (c@google.com 2026-10-03): Kept comment #4",
		"#5 (d@google.com 2026-10-04): Commit landed.",
		"#8 (g@google.com 2026-10-07): Latest comment #8",
		"  - b/1005 [P2] Candidate 5",
		"  ... +2 more open issues",
	} {
		if !strings.Contains(card, want) {
			t.Errorf("expected status card to contain %q, got:\n%s", want, card)
		}
	}

	for _, unwanted := range []string{
		"Earliest comment #2",
		"Second earliest comment #3",
		"Expand for full commit details",
		"45 lines of verbose gitwatcher bloat",
		"<details>",
		"Candidate 6 omitted",
		"Candidate 7 omitted",
	} {
		if strings.Contains(card, unwanted) {
			t.Errorf("expected status card NOT to contain %q, got:\n%s", unwanted, card)
		}
	}

	// Verify PICK_BUG_FROM_BUGANIZER recommends `gh issue develop <id> --worktree` instead of `/crank`
	_, _, _, pickSteps, _ := classifyTestSenseModality(
		SenseGitState{Branch: "main"},
		SenseWorktreeState{CurrentStatusBadge: "READY_FOR_NEXT"},
		nil,
		nil,
		SenseUserState{},
		3,
	)
	if len(pickSteps) == 0 || !strings.Contains(pickSteps[0], "gh issue develop <id> --worktree") || strings.Contains(pickSteps[0], "/crank") {
		t.Errorf("expected PICK_BUG_FROM_BUGANIZER step to recommend 'gh issue develop <id> --worktree' without '/crank', got: %v", pickSteps)
	}
}

func TestParseSenseHeadCommit(t *testing.T) {
	for _, tc := range []struct {
		name string
		raw  string
		want senseHeadCommit
	}{
		{
			name: "full record",
			raw:  "abc123\x001700000000\x00pw_foo: Subject\n\nBody\n\nChange-Id: I1\n",
			want: senseHeadCommit{sha: "abc123", commitTime: "1700000000", message: "pw_foo: Subject\n\nBody\n\nChange-Id: I1"},
		},
		{
			name: "NUL inside the message is kept",
			raw:  "abc\x001\x00a\x00b",
			want: senseHeadCommit{sha: "abc", commitTime: "1", message: "a\x00b"},
		},
		{
			name: "empty message",
			raw:  "abc\x001\x00",
			want: senseHeadCommit{sha: "abc", commitTime: "1"},
		},
		{
			name: "malformed output keeps present fields",
			raw:  "abc\n",
			want: senseHeadCommit{sha: "abc"},
		},
		{name: "empty", raw: "", want: senseHeadCommit{}},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if got := parseSenseHeadCommit(tc.raw); got != tc.want {
				t.Errorf("parseSenseHeadCommit(%q) = %+v, want %+v", tc.raw, got, tc.want)
			}
		})
	}
}

func TestIsNotFoundError(t *testing.T) {
	for _, tc := range []struct {
		name string
		err  error
		want bool
	}{
		{
			name: "nil error",
			err:  nil,
			want: false,
		},
		{
			name: "GerritAPIError 404",
			err:  &GerritAPIError{StatusCode: http.StatusNotFound, Status: "404 Not Found", Body: "empty"},
			want: true,
		},
		{
			name: "wrapped GerritAPIError 404",
			err:  FormatGerritError(&GerritAPIError{StatusCode: http.StatusNotFound, Body: "empty"}, "getting", "123", "pigweed-review.googlesource.com"),
			want: true,
		},
		{
			name: "GerritAPIError 500 mentioning 404 and not found",
			err:  &GerritAPIError{StatusCode: http.StatusInternalServerError, Status: "500 Internal Server Error", Body: "backend 404 shard not found"},
			want: false,
		},
		{
			name: "wrapped GerritAPIError 500 mentioning 404",
			err:  fmt.Errorf("outer: %w", &GerritAPIError{StatusCode: http.StatusInternalServerError, Body: "error 404"}),
			want: false,
		},
		{
			name: "Buildbucket HTTP 404 without not found text",
			err:  errors.New("Buildbucket GetBuild returned HTTP 404: empty"),
			want: true,
		},
		{
			name: "Buildbucket HTTP 500 mentioning 404",
			err:  errors.New("Buildbucket GetBuild returned HTTP 500: build 404 failed"),
			want: false,
		},
		{
			name: "Issue Tracker HTTP 404",
			err:  errors.New("Google Issue Tracker API returned HTTP 404 for GET https://issuetracker.corp.googleapis.com/v1/issues/123: {}"),
			want: true,
		},
		{
			name: "Issue Tracker HTTP 500 on issue 404",
			err:  errors.New("Google Issue Tracker API returned HTTP 500 for GET https://issuetracker.corp.googleapis.com/v1/issues/404: backend not found"),
			want: false,
		},
		{
			name: "does not exist string",
			err:  errors.New("resource does not exist"),
			want: true,
		},
		{
			name: "not found string",
			err:  errors.New("record not found"),
			want: true,
		},
		{
			name: "generic error",
			err:  errors.New("connection reset by peer"),
			want: false,
		},
	} {
		t.Run(tc.name, func(t *testing.T) {
			if got := isNotFoundError(tc.err); got != tc.want {
				t.Errorf("isNotFoundError(%v) = %v, want %v", tc.err, got, tc.want)
			}
		})
	}
}

func TestSense_UnauthenticatedSkipsSelfAccountAndDrafts(t *testing.T) {
	const cid = "Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e"
	server := NewMockGerritServer(t).UseResolvedAuth()
	server.OnDefaultChange(472267,
		WithChangeID(cid),
		WithSubject("pw_rpc: Public change"),
		WithCurrentPatchset(2),
		func(ch map[string]any) {
			// Numeric-only owner triggers needsOwnerLookup, which must skip
			// /accounts/self without warning when unauthenticated.
			ch["owner"] = map[string]any{"_account_id": 1001}
		},
	)
	server.OnComments("*", map[string][]CommentInfo{
		"pw_rpc/channel.cc": {
			{
				ID:         "c1",
				Line:       88,
				PatchSet:   2,
				Unresolved: boolPtr(true),
				Author:     AccountInfo{Email: "reviewer@example.com"},
				Message:    "Public review comment on channel.cc.",
			},
		},
	})
	server.OnSearchBuilds(FakeBuild("901", "pw-presubmit", "SUCCESS"))

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	gitRunner.OnCommand("branch --show-current", "rpc-fix\n").
		OnCommand("rev-list --left-right --count origin/main...HEAD", "0\t1\n").
		OnCommand("status --porcelain", "").
		WithCommit("pw_rpc: Public change\n\nChange-Id: " + cid + "\n")

	out, err := executeCommand(RootCmd, "sense", "--json", "--auth-mode=none")
	if err != nil {
		t.Fatalf("gh sense --json --auth-mode=none failed: %v\nOutput: %s", err, out)
	}

	var report SenseReport
	if err := json.Unmarshal([]byte(out), &report); err != nil {
		t.Fatalf("failed to parse SenseReport JSON: %v\nOutput: %s", err, out)
	}

	if len(report.Warnings) != 0 {
		t.Errorf("expected zero warnings with --auth-mode=none, got: %v", report.Warnings)
	}
	if report.ActiveCL == nil || report.ActiveCL.Number != 472267 {
		t.Fatalf("expected ActiveCL #472267 to populate publicly, got: %+v", report.ActiveCL)
	}
	if len(report.ActiveCL.ExternalUnresolvedThreads) != 1 || !strings.Contains(report.ActiveCL.ExternalUnresolvedThreads[0].Message, "Public review comment on channel.cc.") {
		t.Errorf("expected public comment to populate, got: %+v", report.ActiveCL.ExternalUnresolvedThreads)
	}
	for _, req := range server.Requests() {
		if strings.Contains(req.Path, "/accounts/self") {
			t.Errorf("unexpected /accounts/self request with --auth-mode=none: %s %s", req.Method, req.Path)
		}
		if strings.Contains(req.Path, "/drafts") {
			t.Errorf("unexpected /drafts request with --auth-mode=none: %s %s", req.Method, req.Path)
		}
	}
}

func TestFetchSenseBaseRef(t *testing.T) {
	meta := senseProjectMeta{remote: "origin", defaultBranch: "main", baseRef: "origin/main"}

	t.Run("fetches the base branch", func(t *testing.T) {
		runner := NewMockGit(t)
		warnings := &senseWarnCollector{}
		fetchSenseBaseRef(t.Context(), NewGitClient(runner), meta, warnings)
		if !runner.HasCall("fetch --no-write-fetch-head -- origin main") {
			t.Errorf("git calls = %v, want a fetch of origin main that leaves FETCH_HEAD alone", runner.Calls)
		}
		if got := warnings.items(); len(got) != 0 {
			t.Errorf("warnings = %v, want none", got)
		}
	})

	t.Run("failed fetch warns that the base ref may be stale", func(t *testing.T) {
		runner := NewMockGit(t).OnError("fetch", errors.New("could not read from remote"))
		warnings := &senseWarnCollector{}
		fetchSenseBaseRef(t.Context(), NewGitClient(runner), meta, warnings)
		got := warnings.items()
		if len(got) != 1 || !strings.Contains(got[0], "origin/main, which may be stale") {
			t.Errorf("warnings = %v, want one stale-base-ref warning", got)
		}
	})

	t.Run("no remote skips the fetch", func(t *testing.T) {
		runner := NewMockGit(t)
		fetchSenseBaseRef(t.Context(), NewGitClient(runner), senseProjectMeta{}, &senseWarnCollector{})
		if runner.HasCall("fetch") {
			t.Errorf("git calls = %v, want no fetch", runner.Calls)
		}
	})
}

// The local git state compares HEAD with the base branch, so it must be read
// only after the base-branch fetch that runs in parallel with other sensing.
func TestBuildSenseReport_GitStateWaitsForBaseFetch(t *testing.T) {
	NewMockGerritServer(t)
	runner := NewMockGit(t).WithBranch("feature").
		OnCommand("rev-list --left-right --count origin/main...HEAD", "0\t1\n")
	if _, err := BuildSenseReport(t.Context(), nil, "", false); err != nil {
		t.Fatalf("BuildSenseReport: %v", err)
	}
	fetchAt, revListAt := -1, -1
	for i, call := range runner.Calls {
		if fetchAt < 0 && strings.HasPrefix(call, "fetch --no-write-fetch-head -- ") {
			fetchAt = i
		}
		if revListAt < 0 && strings.HasPrefix(call, "rev-list --left-right") {
			revListAt = i
		}
	}
	if fetchAt < 0 || revListAt < 0 || fetchAt > revListAt {
		t.Errorf("fetch at call %d, rev-list at call %d in %v; want the fetch first", fetchAt, revListAt, runner.Calls)
	}
}

func TestSenseGerritCL_RoutesCrossHostTarget(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(1959944, WithProjectName("vendor/google"), WithStatus("MERGED"))

	var gotCmdHost, gotCtxHost string
	SetMockGerritClient(t, func(ctx context.Context, cmd *cobra.Command) (*GerritClient, error) {
		gotCmdHost = GetConfig(cmd).Host
		gotCtxHost = ctx.Value(configKey).(*Config).Host
		return server.Client(), nil
	})

	localCfg := &Config{Host: "fuchsia-review.googlesource.com", Git: NewMockGit(t)}
	cmd := &cobra.Command{}
	cmd.SetContext(t.Context())
	SetConfig(cmd, localCfg)

	got, err := senseGerritCL(t.Context(), cmd, localCfg, DefaultProjectConfig(), senseProjectMeta{clShortlinkPrefix: "fxr/"}, "tqr/1959944", "", "", false, &senseWarnCollector{})
	if err != nil {
		t.Fatalf("senseGerritCL() error = %v", err)
	}
	wantHost := "turquoise-internal-review.googlesource.com"
	if gotCmdHost != wantHost || gotCtxHost != wantHost {
		t.Errorf("NewGerritClient host = (cmd:%q, ctx:%q), want %q", gotCmdHost, gotCtxHost, wantHost)
	}
	if GetConfig(cmd).Host != "fuchsia-review.googlesource.com" {
		t.Errorf("caller cmd host mutated to %q", GetConfig(cmd).Host)
	}
	if got.ShortRef != "tqr/1959944" || got.URL != "https://"+wantHost+"/c/vendor/google/+/1959944" {
		t.Errorf("got (%q, %q), want (tqr/1959944, https://%s/c/vendor/google/+/1959944)", got.ShortRef, got.URL, wantHost)
	}
}

func TestSenseGerritCL_HostFlagOverridesCrossHostTarget(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnDefaultChange(1959944, WithProjectName("vendor/google"), WithStatus("MERGED"))

	wantHost := "pigweed-review.googlesource.com"
	origHostFlag := HostFlag
	HostFlag = wantHost
	t.Cleanup(func() { HostFlag = origHostFlag })

	var gotCmdHost, gotCtxHost string
	SetMockGerritClient(t, func(ctx context.Context, cmd *cobra.Command) (*GerritClient, error) {
		gotCmdHost = GetConfig(cmd).Host
		gotCtxHost = ctx.Value(configKey).(*Config).Host
		return server.Client(), nil
	})

	localCfg := &Config{Host: "fuchsia-review.googlesource.com", Git: NewMockGit(t)}
	cmd := &cobra.Command{}
	cmd.SetContext(t.Context())
	SetConfig(cmd, localCfg)

	projCfg := DefaultProjectConfig()
	got, err := senseGerritCL(t.Context(), cmd, localCfg, projCfg, senseProjectMeta{clShortlinkPrefix: "fxr/", hostFlagChanged: true}, "tqr/1959944", "", "", false, &senseWarnCollector{})
	if err != nil {
		t.Fatalf("senseGerritCL() error = %v", err)
	}
	if gotCmdHost != wantHost || gotCtxHost != wantHost {
		t.Errorf("NewGerritClient host = (cmd:%q, ctx:%q), want %q", gotCmdHost, gotCtxHost, wantHost)
	}
	wantRef := projCfg.ShortlinkForHost(wantHost) + "1959944"
	wantURL := "https://" + wantHost + "/c/vendor/google/+/1959944"
	if got.ShortRef != wantRef || got.URL != wantURL {
		t.Errorf("got (%q, %q), want (%q, %q)", got.ShortRef, got.URL, wantRef, wantURL)
	}
}

func classifyTestSenseModality(
	git SenseGitState,
	wt SenseWorktreeState,
	activeCL *SenseCLState,
	target *SenseTargetState,
	user SenseUserState,
	candidateCount int,
) (modality string, confidence string, summary string, steps []string, gates []string) {
	defaultMeta := senseProjectMeta{
		remote:            "origin",
		defaultBranch:     "main",
		baseRef:           git.effectiveBaseRef(),
		clShortlinkPrefix: "pwrev/",
	}
	return classifySenseModality(git, wt, activeCL, target, user, candidateCount, defaultMeta)
}
