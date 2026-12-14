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
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"

	"github.com/google/go-cmp/cmp"
)

func TestIssueView_ExplicitAndSmartBranchInference(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	srv.SeedIssue(&BuganizerIssue{
		IssueID: 345678,
		State: BuganizerState{
			ComponentID: 1194524,
			Type:        "BUG",
			Status:      "ASSIGNED",
			Priority:    "P1",
			Severity:    "S2",
			Title:       "pw_rpc: Fix channel deadlock",
			Reporter:    &BuganizerUser{EmailAddress: "author@google.com"},
			Assignee:    &BuganizerUser{EmailAddress: "owner@google.com"},
		},
	}, "Detailed bug report body.")
	_, _ = srv.Client().CreateComment(context.Background(), 345678, "Investigating root cause.")

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)

	// 1. Explicit ID view
	out, err := executeCommand(RootCmd, "issue", "view", "345678")
	if err != nil {
		t.Fatalf("issue view 345678 failed: %v\nOutput: %s", err, out)
	}
	for _, want := range []string{
		"pw_rpc: Fix channel deadlock #345678",
		"Verdict:   OPEN (ASSIGNED P1/S2)",
		"ASSIGNED",
		"P1",
		"Assignee:  owner",
		"Reporter:  author",
		"--- BEGIN UNTRUSTED ISSUE DESCRIPTION (b/345678) ---",
		"Detailed bug report body.",
		"Next: gh issue develop 345678  (or gh issue comment 345678 -b \"...\")",
	} {
		if !strings.Contains(out, want) {
			t.Errorf("issue view output missing %q; got:\n%s", want, out)
		}
	}

	// 2. View with --comments
	outComments, err := executeCommand(RootCmd, "issue", "view", "b/345678", "--comments")
	if err != nil {
		t.Fatalf("issue view --comments failed: %v", err)
	}
	if !strings.Contains(outComments, "Investigating root cause.") {
		t.Errorf("issue view --comments missing comment #2; got:\n%s", outComments)
	}

	// 3. Smart branch inference from HEAD commit message trailer
	gitRunner.OnCommand("log -1 --format=%B HEAD", "pw_rpc: Fix deadlock\n\nBug: b/345678\nChange-Id: I1234567890123456789012345678901234567890\n")
	outInferred, err := executeCommand(RootCmd, "issue", "view")
	if err != nil {
		t.Fatalf("issue view (inferred) failed: %v\nOutput: %s", err, outInferred)
	}
	if !strings.Contains(outInferred, "pw_rpc: Fix channel deadlock #345678") {
		t.Errorf("inferred issue view output missing title; got:\n%s", outInferred)
	}

	// 4. Smart branch inference error when HEAD has no Bug: trailer
	gitRunner.OnCommand("log -1 --format=%B HEAD", "pw_rpc: Docs update\n\nChange-Id: I1234567890123456789012345678901234567890\n")
	_, errNoBug := executeCommand(RootCmd, "issue", "view")
	if errNoBug == nil {
		t.Fatal("expected error when no issue ID provided and HEAD has no Bug: trailer")
	}
	if !strings.Contains(errNoBug.Error(), "no Bug: or Fixed: trailer") {
		t.Errorf("unexpected error message for missing trailer: %v", errNoBug)
	}

	// 5. Smart branch inference error when HEAD has multiple bugs
	gitRunner.OnCommand("log -1 --format=%B HEAD", "pw_rpc: Multi fix\n\nBug: b/345678, b/999999\n")
	_, errMultiBug := executeCommand(RootCmd, "issue", "view")
	if errMultiBug == nil {
		t.Fatal("expected error when HEAD has multiple bug trailers")
	}
	if !strings.Contains(errMultiBug.Error(), "multiple bug IDs") {
		t.Errorf("unexpected error for multiple bugs: %v", errMultiBug)
	}

	// 6. --json output and schema validation
	outJSON, err := executeCommand(RootCmd, "issue", "view", "345678", "--json", "number,title,state,priority,labels,url")
	if err != nil {
		t.Fatalf("issue view --json failed: %v", err)
	}
	var parsed map[string]any
	if err := json.Unmarshal([]byte(outJSON), &parsed); err != nil {
		t.Fatalf("failed to parse JSON output: %v\nOutput: %s", err, outJSON)
	}
	if parsed["number"] != float64(345678) || parsed["state"] != "OPEN" || parsed["priority"] != "P1" {
		t.Errorf("unexpected JSON fields: %+v", parsed)
	}

	// Unknown JSON field must fail loudly
	_, errBadJSON := executeCommand(RootCmd, "issue", "view", "345678", "--json", "number,unknownField")
	if errBadJSON == nil || !strings.Contains(errBadJSON.Error(), "Unknown JSON field") {
		t.Errorf("expected unknown JSON field error, got: %v", errBadJSON)
	}
}

func TestIssueList_FiltersAndJSON(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	srv.SeedIssue(&BuganizerIssue{
		IssueID: 101,
		State: BuganizerState{
			ComponentID: 1194524,
			Status:      "NEW",
			Priority:    "P2",
			Title:       "First open issue",
		},
	}, "Desc 101")
	srv.SeedIssue(&BuganizerIssue{
		IssueID: 102,
		State: BuganizerState{
			ComponentID: 1194524,
			Status:      "ASSIGNED",
			Priority:    "P1",
			Title:       "Second open issue assigned",
			Assignee:    &BuganizerUser{EmailAddress: "alice@google.com"},
		},
	}, "Desc 102")
	srv.SeedIssue(&BuganizerIssue{
		IssueID: 103,
		State: BuganizerState{
			ComponentID: 1194524,
			Status:      "FIXED",
			Priority:    "P2",
			Title:       "Third closed issue",
		},
	}, "Desc 103")

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)

	// Default list (open)
	out, err := executeCommand(RootCmd, "issue", "list")
	if err != nil {
		t.Fatalf("issue list failed: %v", err)
	}
	if !strings.Contains(out, "ID           STATUS      PRI     ASSIGNEE                  TITLE") {
		t.Errorf("issue list missing table header:\n%s", out)
	}
	if !strings.Contains(out, "First open issue") || !strings.Contains(out, "Second open issue assigned") {
		t.Errorf("issue list missing open issues:\n%s", out)
	}
	if strings.Contains(out, "Third closed issue") {
		t.Errorf("issue list should not include closed issue by default:\n%s", out)
	}

	// Filtered by --state closed
	outClosed, err := executeCommand(RootCmd, "issue", "list", "--state", "closed")
	if err != nil {
		t.Fatalf("issue list --state closed failed: %v", err)
	}
	if !strings.Contains(outClosed, "Third closed issue") || strings.Contains(outClosed, "First open issue") {
		t.Errorf("unexpected --state closed output:\n%s", outClosed)
	}

	// Filtered by assignee and label P1
	outAlice, err := executeCommand(RootCmd, "issue", "list", "--assignee", "alice@google.com", "-l", "P1")
	if err != nil {
		t.Fatalf("issue list --assignee failed: %v", err)
	}
	if !strings.Contains(outAlice, "Second open issue assigned") || strings.Contains(outAlice, "First open issue") {
		t.Errorf("unexpected filtered list output:\n%s", outAlice)
	}

	// Invalid --state value
	_, errBadState := executeCommand(RootCmd, "issue", "list", "--state", "bogus")
	if errBadState == nil || !strings.Contains(errBadState.Error(), "invalid --state") {
		t.Errorf("expected error for invalid --state, got: %v", errBadState)
	}

	// Default issue list on a project/component uses componentid:<id>+ so subcomponents are included
	SetTestProfile(t, "pigweed")
	if outComp, err := executeCommand(RootCmd, "issue", "list"); err != nil || !strings.Contains(srv.LastQuery, "componentid:1194524+") || !strings.Contains(outComp, "First open issue") {
		t.Errorf("issue list (pigweed): query=%q out=%q err=%v", srv.LastQuery, outComp, err)
	}
}

func TestIssueStatus(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	srv.SeedIssue(&BuganizerIssue{
		IssueID: 201,
		State: BuganizerState{
			ComponentID: 1194524,
			Status:      "ASSIGNED",
			Priority:    "P1",
			Title:       "Assigned to me issue",
			Assignee:    &BuganizerUser{EmailAddress: "dev@google.com"},
		},
	}, "Body")
	srv.SeedIssue(&BuganizerIssue{
		IssueID: 202,
		State: BuganizerState{
			ComponentID: 1194524,
			Status:      "NEW",
			Priority:    "P2",
			Title:       "Reported by me issue",
			Reporter:    &BuganizerUser{EmailAddress: "dev@google.com"},
		},
	}, "Body")

	gitRunner := &MockGitRunner{}
	gitRunner.OnCommand("config --get user.email", "dev@google.com")
	SetupMockConfig(t, gitRunner)

	out, err := executeCommand(RootCmd, "issue", "status")
	if err != nil {
		t.Fatalf("issue status failed: %v\nOutput: %s", err, out)
	}
	for _, want := range []string{
		"Assigned to me issue",
		"Reported by me issue",
		"Verdict: 1 assigned, 1 reported",
		"Next: gh issue develop 201",
	} {
		if !strings.Contains(out, want) {
			t.Errorf("issue status missing %q; got:\n%s", want, out)
		}
	}
	if strings.Contains(out, "📂") || strings.Contains(out, "💤") {
		t.Errorf("issue status should not contain non-BMP emojis; got:\n%s", out)
	}
}

func TestIssueCreate_AndAmend(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	gitRunner := &MockGitRunner{}
	gitRunner.OnCommand("log -1 --format=%B HEAD", "pw_allocator: Refactor block split\n\nChange-Id: I1234567890123456789012345678901234567890\n")
	SetupMockConfig(t, gitRunner)

	// 0. Creating on generic profile without -C or git config fails with 4-pillar actionable error
	_, errNoComp := executeCommand(RootCmd, "issue", "create", "-t", "Missing component test")
	if errNoComp == nil || !strings.Contains(errNoComp.Error(), "no Buganizer component ID configured") {
		t.Fatalf("expected missing component ID error on generic profile, got: %v", errNoComp)
	}

	// Set active profile to pigweed (default component 1194524)
	SetTestProfile(t, "pigweed")

	// 1. Create with --assignee (status must automatically be ASSIGNED) and --amend
	out, err := executeCommand(RootCmd, "issue", "create",
		"-t", "pw_allocator: Fix split block alignment",
		"-b", "Blocks were misaligned on 64-bit targets.",
		"-P", "P1",
		"-a", "alice@google.com",
		"--amend",
	)
	if err != nil {
		t.Fatalf("issue create --amend failed: %v\nOutput: %s", err, out)
	}
	for _, want := range []string{
		"✓ Created issue b/300001: pw_allocator: Fix split block alignment",
		"Amended: HEAD commit with 'Bug: b/300001'",
		"URL:    https://issues.pigweed.dev/issues/300001",
		"Next:   gh issue develop 300001",
	} {
		if !strings.Contains(out, want) {
			t.Errorf("issue create receipt missing %q; got:\n%s", want, out)
		}
	}

	createdIssue, err := srv.Client().GetIssue(context.Background(), 300001)
	if err != nil {
		t.Fatalf("failed to fetch created issue 300001: %v", err)
	}
	if createdIssue.State.Status != "ASSIGNED" {
		t.Errorf("created issue status = %q, want ASSIGNED when assignee is provided", createdIssue.State.Status)
	}
	if createdIssue.State.Priority != "P1" {
		t.Errorf("created issue priority = %q, want P1", createdIssue.State.Priority)
	}
	if createdIssue.Description == nil || createdIssue.Description.FormattingMode != DefaultCommentFormattingMode {
		t.Errorf("created issue description FormattingMode = %+v, want %q", createdIssue.Description, DefaultCommentFormattingMode)
	}

	// Verify commit message was amended with Bug: b/300001 while preserving Change-Id
	amendedMsg := gitRunner.LastCommitMessage()
	if !strings.Contains(amendedMsg, "Bug: b/300001") {
		t.Errorf("amended commit message missing 'Bug: b/300001':\n%s", amendedMsg)
	}
	if !strings.Contains(amendedMsg, "Change-Id: I1234567890123456789012345678901234567890") {
		t.Errorf("amended commit message lost Change-Id trailer:\n%s", amendedMsg)
	}
}

func TestIssueEdit_Close_Reopen_Comment(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	srv.SeedIssue(&BuganizerIssue{
		IssueID: 400,
		State: BuganizerState{
			ComponentID: 1194524,
			Status:      "NEW",
			Priority:    "P2",
			Title:       "Original bug title",
		},
	}, "Initial description")

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)

	// 1. Edit title, label (P0), hotlist, and add assignee -> transitions NEW -> ASSIGNED and calls /v1/hotlists/7777/entries
	outEdit, err := executeCommand(RootCmd, "issue", "edit", "400", "-t", "Edited bug title", "-l", "P0", "-l", "hotlist:7777", "--add-assignee", "bob@google.com")
	if err != nil {
		t.Fatalf("issue edit failed: %v\nOutput: %s", err, outEdit)
	}
	if !strings.Contains(outEdit, "✓ Updated issue b/400 (ASSIGNED)") || !strings.Contains(outEdit, "Next:   gh issue view 400") {
		t.Errorf("issue edit receipt missing GlyphPass or Next; got:\n%s", outEdit)
	}
	iss, _ := srv.Client().GetIssue(context.Background(), 400)
	if iss.State.Title != "Edited bug title" || iss.State.Priority != "P0" || iss.State.Status != "ASSIGNED" {
		t.Errorf("unexpected state after edit: %+v", iss.State)
	}
	if len(iss.State.HotlistIDs) != 1 || iss.State.HotlistIDs[0] != 7777 {
		t.Errorf("expected HotlistIDs=[7777] after edit, got %+v", iss.State.HotlistIDs)
	}

	// 1b. Remove hotlist entry via --remove-label hotlist:7777 (without any metadata changes)
	_, err = executeCommand(RootCmd, "issue", "edit", "400", "--remove-label", "hotlist:7777")
	if err != nil {
		t.Fatalf("issue edit --remove-label hotlist:7777 failed: %v", err)
	}
	iss, _ = srv.Client().GetIssue(context.Background(), 400)
	if len(iss.State.HotlistIDs) != 0 {
		t.Errorf("expected HotlistIDs=[] after remove-label, got %+v", iss.State.HotlistIDs)
	}

	// 2. Comment
	outComment, err := executeCommand(RootCmd, "issue", "comment", "400", "-b", "Progress update comment")
	if err != nil {
		t.Fatalf("issue comment failed: %v\nOutput: %s", err, outComment)
	}
	if !strings.Contains(outComment, "✓ Added comment #2 to issue b/400") || !strings.Contains(outComment, "Next:   gh issue view 400 --comments") {
		t.Errorf("issue comment receipt missing GlyphPass or Next; got:\n%s", outComment)
	}
	comments, _ := srv.Client().ListComments(context.Background(), 400, 10, "")
	if len(comments.IssueComments) != 2 || comments.IssueComments[1].Comment != "Progress update comment" {
		t.Errorf("unexpected comments after issue comment: %+v", comments.IssueComments)
	}
	if comments.IssueComments[1].FormattingMode != DefaultCommentFormattingMode {
		t.Errorf("comment FormattingMode = %q, want %q", comments.IssueComments[1].FormattingMode, DefaultCommentFormattingMode)
	}

	// 3. Close with reason "not planned"
	outClose, err := executeCommand(RootCmd, "issue", "close", "400", "-r", "not planned", "-c", "Closing as obsolete")
	if err != nil {
		t.Fatalf("issue close failed: %v\nOutput: %s", err, outClose)
	}
	if !strings.Contains(outClose, "✓ Closed issue b/400 as OBSOLETE") || !strings.Contains(outClose, "Next:   gh issue view 400") {
		t.Errorf("issue close receipt missing GlyphPass or Next; got:\n%s", outClose)
	}
	iss, _ = srv.Client().GetIssue(context.Background(), 400)
	if iss.State.Status != "OBSOLETE" {
		t.Errorf("status after close -r 'not planned' = %q, want OBSOLETE", iss.State.Status)
	}

	// 4. Reopen
	outReopen, err := executeCommand(RootCmd, "issue", "reopen", "400", "-c", "Reopening issue")
	if err != nil {
		t.Fatalf("issue reopen failed: %v\nOutput: %s", err, outReopen)
	}
	if !strings.Contains(outReopen, "✓ Reopened issue b/400 (ASSIGNED)") || !strings.Contains(outReopen, "Next:   gh issue develop 400") {
		t.Errorf("issue reopen receipt missing GlyphPass or Next; got:\n%s", outReopen)
	}
	iss, _ = srv.Client().GetIssue(context.Background(), 400)
	if iss.State.Status != "ASSIGNED" {
		t.Errorf("status after reopen (with assignee) = %q, want ASSIGNED", iss.State.Status)
	}

	// 5. Close as duplicate
	_, err = executeCommand(RootCmd, "issue", "close", "400", "--duplicate-of", "111111")
	if err != nil {
		t.Fatalf("issue close --duplicate-of failed: %v", err)
	}
	iss, _ = srv.Client().GetIssue(context.Background(), 400)
	if iss.State.Status != "DUPLICATE" || iss.State.CanonicalIssueID != 111111 {
		t.Errorf("unexpected state after duplicate close: status=%q, canonical=%d", iss.State.Status, iss.State.CanonicalIssueID)
	}
}

func TestIssueDevelop(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	srv.SeedIssue(&BuganizerIssue{
		IssueID: 505,
		State: BuganizerState{
			ComponentID: 1194524,
			Status:      "NEW",
			Title:       "pw_bluetooth: Add LE Gatt client support!",
		},
	}, "Description")

	var checkedOutBranch string
	gitRunner := &MockGitRunner{
		RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
			if len(args) >= 3 && args[0] == "checkout" && args[1] == "-b" {
				checkedOutBranch = args[2]
			}
			return nil
		},
	}
	SetupMockConfig(t, gitRunner)

	out, err := executeCommand(RootCmd, "issue", "develop", "505")
	if err != nil {
		t.Fatalf("issue develop failed: %v\nOutput: %s", err, out)
	}
	wantBranch := "b-505-pw-bluetooth-add-le-gatt-client-support"
	if checkedOutBranch != wantBranch {
		t.Errorf("checked out branch = %q, want %q", checkedOutBranch, wantBranch)
	}
	if !strings.Contains(out, "✓ Checked out new branch \"b-505-pw-bluetooth-add-le-gatt-client-support\"") ||
		!strings.Contains(out, "Next:   gh pr create") {
		t.Errorf("issue develop receipt missing GlyphPass or Next; got:\n%s", out)
	}
}

func TestIssueDevelop_JSON(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)
	srv.SeedIssue(&BuganizerIssue{
		IssueID: 345678,
		State: BuganizerState{
			ComponentID: 1194524,
			Status:      "NEW",
			Title:       "pw_rpc: Fix channel deadlock",
		},
	}, "Description")
	SetupMockConfig(t, &MockGitRunner{})

	out, err := executeCommand(RootCmd, "issue", "develop", "345678", "--json")
	if err != nil {
		t.Fatalf("issue develop --json failed: %v\nOutput: %s", err, out)
	}
	var got map[string]any
	if err := json.Unmarshal([]byte(out), &got); err != nil {
		t.Fatalf("unmarshal issue develop --json: %v\nOutput: %s", err, out)
	}
	wantBranch := "b-345678-pw-rpc-fix-channel-deadlock"
	if got["issue_id"] != float64(345678) || got["branch"] != wantBranch {
		t.Errorf("issue develop --json = %#v, want issue_id=345678 (number) and branch=%q", got, wantBranch)
	}

	prevWT := RegisteredWorkspaceIntegration
	RegisteredWorkspaceIntegration = &mockWorkspaceIntegration{enabled: true}
	t.Cleanup(func() { RegisteredWorkspaceIntegration = prevWT })

	outWT, err := executeCommand(RootCmd, "issue", "develop", "345678", "--worktree", "--json")
	if err != nil {
		t.Fatalf("issue develop --worktree --json failed: %v\nOutput: %s", err, outWT)
	}
	var gotWT map[string]any
	if err := json.Unmarshal([]byte(outWT), &gotWT); err != nil {
		t.Fatalf("unmarshal issue develop --worktree --json: %v\nOutput: %s", err, outWT)
	}
	if gotWT["issue_id"] != float64(345678) || gotWT["branch"] != wantBranch || gotWT["slot"] != "pw-02" || gotWT["symlink_path"] != "/mock/projects/"+wantBranch {
		t.Errorf("issue develop --worktree --json = %#v", gotWT)
	}
}

func TestIssue_FailFastOnInvalidConfig(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	SetTestProfile(t, "pigweed")

	// 1. Invalid git config ghish.issue.defaultComponent must fail fast (no silent fallback to pigweed default)
	gitRunner.OnCommand("config --get-regexp ^ghish\\.", "ghish.issue.defaultcomponent invalid-id\n")
	_, errBadComp := executeCommand(RootCmd, "issue", "list")
	if errBadComp == nil || !strings.Contains(errBadComp.Error(), "invalid git config ghish.issue.defaultcomponent") {
		t.Errorf("expected invalid ghish.issue.defaultcomponent error, got: %v", errBadComp)
	}
	gitRunner.OnCommand("config --get-regexp ^ghish\\.", "")

	// 2. --assignee me when user.email is unconfigured must fail fast
	_, errNoEmail := executeCommand(RootCmd, "issue", "list", "--assignee", "me")
	if errNoEmail == nil || !strings.Contains(errNoEmail.Error(), "git config 'user.email' is not configured") {
		t.Errorf("expected unconfigured user.email error for --assignee me, got: %v", errNoEmail)
	}

	// 3. Unsupported label format must fail fast
	_, errBadLabel := executeCommand(RootCmd, "issue", "list", "-l", "arbitrary-label")
	if errBadLabel == nil || !strings.Contains(errBadLabel.Error(), "unsupported Buganizer label format") {
		t.Errorf("expected unsupported Buganizer label format error, got: %v", errBadLabel)
	}
}

func TestIssueViewWeb_OpensBrowser(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	SetTestProfile(t, "pigweed")

	var openedURL string
	origOpen := OpenBrowserFn
	OpenBrowserFn = func(url string) error {
		openedURL = url
		return nil
	}
	t.Cleanup(func() {
		OpenBrowserFn = origOpen
	})

	out, err := executeCommand(RootCmd, "issue", "view", "345678", "--web")
	if err != nil {
		t.Fatalf("issue view --web failed: %v", err)
	}
	wantURL := "https://issues.pigweed.dev/issues/345678"
	if openedURL != wantURL {
		t.Errorf("openedURL = %q, want %q", openedURL, wantURL)
	}
	if !strings.Contains(out, wantURL) {
		t.Errorf("output %q missing %q", out, wantURL)
	}
}

func TestIssueViewComments_Pagination(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)
	srv.CommentPageSize = 2

	srv.SeedIssue(&BuganizerIssue{
		IssueID: 777,
		State: BuganizerState{
			ComponentID: 1194524,
			Status:      "ASSIGNED",
			Title:       "Multi-page comment issue",
		},
	}, "Comment 1 (Description)")
	_, _ = srv.Client().CreateComment(context.Background(), 777, "Comment 2 on page 1")
	_, _ = srv.Client().CreateComment(context.Background(), 777, "Comment 3 on page 2")
	_, _ = srv.Client().CreateComment(context.Background(), 777, "Comment 4 on page 2")
	_, _ = srv.Client().CreateComment(context.Background(), 777, "Comment 5 on page 3")

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)

	out, err := executeCommand(RootCmd, "issue", "view", "777", "--comments")
	if err != nil {
		t.Fatalf("issue view --comments failed: %v", err)
	}
	for _, want := range []string{
		"Comment 1 (Description)",
		"Comment 2 on page 1",
		"Comment 3 on page 2",
		"Comment 4 on page 2",
		"Comment 5 on page 3",
	} {
		if !strings.Contains(out, want) {
			t.Errorf("paginated comments output missing %q; got:\n%s", want, out)
		}
	}
}

func TestIssueEdit_AddAssigneeMe(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	srv.SeedIssue(&BuganizerIssue{
		IssueID: 888,
		State: BuganizerState{
			ComponentID: 1194524,
			Status:      "NEW",
			Title:       "Unassigned issue",
		},
	}, "Description")

	gitRunner := &MockGitRunner{}
	gitRunner.OnCommand("config --get user.email", "me-developer@google.com")
	SetupMockConfig(t, gitRunner)

	out, err := executeCommand(RootCmd, "issue", "edit", "888", "--add-assignee", "me")
	if err != nil {
		t.Fatalf("issue edit --add-assignee me failed: %v\nOutput: %s", err, out)
	}

	iss, err := srv.Client().GetIssue(context.Background(), 888)
	if err != nil {
		t.Fatalf("GetIssue failed: %v", err)
	}
	if iss.State.Assignee == nil || iss.State.Assignee.EmailAddress != "me-developer@google.com" {
		t.Errorf("Assignee = %+v, want me-developer@google.com", iss.State.Assignee)
	}
	if iss.State.Status != "ASSIGNED" {
		t.Errorf("Status = %q, want ASSIGNED", iss.State.Status)
	}
}

func TestIssueEdit_AddRemoveCC(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	srv.SeedIssue(&BuganizerIssue{
		IssueID: 889,
		State: BuganizerState{
			ComponentID: 1194524,
			Status:      "NEW",
			Title:       "Issue with CCs",
			CCs: []BuganizerUser{
				{EmailAddress: "carol@example.com"},
				{EmailAddress: "me-developer@example.com"},
			},
		},
	}, "Description")

	gitRunner := &MockGitRunner{}
	gitRunner.OnCommand("config --get user.email", "me-developer@example.com")
	SetupMockConfig(t, gitRunner)

	out, err := executeCommand(RootCmd, "issue", "edit", "889",
		"--add-cc", "alice@example.com, bob@example.com",
		"--remove-cc", "me")
	if err != nil {
		t.Fatalf("issue edit --add-cc/--remove-cc failed: %v\nOutput: %s", err, out)
	}

	iss, err := srv.Client().GetIssue(t.Context(), 889)
	if err != nil {
		t.Fatalf("GetIssue failed: %v", err)
	}
	var got []string
	for _, u := range iss.State.CCs {
		got = append(got, u.EmailAddress)
	}
	want := []string{"carol@example.com", "alice@example.com", "bob@example.com"}
	if diff := cmp.Diff(want, got); diff != "" {
		t.Errorf("CCs mismatch (-want +got):\n%s", diff)
	}
	if iss.State.Status != "NEW" {
		t.Errorf("Status = %q, want NEW (CC edits must not change status)", iss.State.Status)
	}
}

func TestIssueEdit_ComponentMove(t *testing.T) {
	tests := []struct {
		name          string
		args          []string
		wantPosts     []string
		wantComponent FlexInt64
		wantPriority  string
	}{
		{
			name:          "component flag only moves without modify",
			args:          []string{"-C", "2000"},
			wantPosts:     []string{"POST /v1/issues/890:move"},
			wantComponent: 2000,
			wantPriority:  "P2",
		},
		{
			name:          "component label with priority moves then modifies",
			args:          []string{"--add-label", "component:2000", "--priority", "P1"},
			wantPosts:     []string{"POST /v1/issues/890:move", "POST /v1/issues/890:modify"},
			wantComponent: 2000,
			wantPriority:  "P1",
		},
		{
			name:          "no component edit does not move",
			args:          []string{"--priority", "P1"},
			wantPosts:     []string{"POST /v1/issues/890:modify"},
			wantComponent: 1194524,
			wantPriority:  "P1",
		},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			srv := NewMockIssueTrackerServer(t)
			srv.Install(t)
			srv.SeedIssue(&BuganizerIssue{
				IssueID: 890,
				State: BuganizerState{
					ComponentID: 1194524,
					Status:      "NEW",
					Priority:    "P2",
					Title:       "Misfiled issue",
				},
			}, "Description")
			SetupMockConfig(t, &MockGitRunner{})

			args := append([]string{"issue", "edit", "890"}, tc.args...)
			if out, err := executeCommand(RootCmd, args...); err != nil {
				t.Fatalf("issue edit failed: %v\nOutput: %s", err, out)
			}

			var posts []string
			for _, call := range srv.Calls {
				if strings.HasPrefix(call, "POST ") {
					posts = append(posts, call)
				}
			}
			if diff := cmp.Diff(tc.wantPosts, posts); diff != "" {
				t.Errorf("POST calls mismatch (-want +got):\n%s", diff)
			}
			state := srv.Issues[890].State
			if state.ComponentID != tc.wantComponent || state.Priority != tc.wantPriority {
				t.Errorf("(ComponentID, Priority) = (%d, %q), want (%d, %q)",
					state.ComponentID, state.Priority, tc.wantComponent, tc.wantPriority)
			}
		})
	}
}

func TestIssueEdit_ComponentMoveThenModifyFails(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)
	srv.SeedIssue(&BuganizerIssue{
		IssueID: 890,
		State:   BuganizerState{ComponentID: 1194524, Status: "NEW", Priority: "P2"},
	}, "Description")
	srv.ForceStatus = http.StatusForbidden
	srv.ForceStatusSuffix = ":modify"
	SetupMockConfig(t, &MockGitRunner{})

	_, err := executeCommand(RootCmd, "issue", "edit", "890", "-C", "2000", "--priority", "P1")
	want := "moved issue b/890 to component 2000, but failed to apply remaining edits"
	if err == nil || !strings.Contains(err.Error(), want) {
		t.Errorf("issue edit error = %v, want it to contain %q", err, want)
	}
	if got := srv.Issues[890].State.ComponentID; got != 2000 {
		t.Errorf("ComponentID = %d, want 2000", got)
	}
}

func TestIssueModifier_RemoveComponentLabelFails(t *testing.T) {
	err := NewIssueModifier(nil).RemoveLabel("component:2000")
	if err == nil || !strings.Contains(err.Error(), "-C <component_id>") {
		t.Errorf("RemoveLabel(component:2000) error = %v, want hint to use -C", err)
	}
}

func TestIssueModifier_CC(t *testing.T) {
	mod := NewIssueModifier(&BuganizerIssue{IssueID: 1})
	for _, email := range []string{"a@example.com", "A@example.com"} {
		if err := mod.AddCC(email); err != nil {
			t.Fatalf("AddCC(%q): %v", email, err)
		}
	}
	if err := mod.RemoveCC("b@example.com"); err != nil {
		t.Fatalf("RemoveCC: %v", err)
	}
	req := mod.BuildRequest()
	if req.AddMask != "ccs" || req.RemoveMask != "ccs" {
		t.Errorf("masks = (%q, %q), want (\"ccs\", \"ccs\")", req.AddMask, req.RemoveMask)
	}
	if diff := cmp.Diff([]BuganizerUser{{EmailAddress: "a@example.com"}}, req.Add.CCs); diff != "" {
		t.Errorf("Add.CCs mismatch (-want +got):\n%s", diff)
	}
	if diff := cmp.Diff([]BuganizerUser{{EmailAddress: "b@example.com"}}, req.Remove.CCs); diff != "" {
		t.Errorf("Remove.CCs mismatch (-want +got):\n%s", diff)
	}

	for _, bad := range []string{"", "  ", "not-an-email"} {
		if err := NewIssueModifier(nil).AddCC(bad); err == nil {
			t.Errorf("AddCC(%q) succeeded, want error", bad)
		}
	}
}

func TestIssueCreate_AmendDeduplicatesExistingBug(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)
	// NextIssueID starts at 300001 in MockIssueTrackerServer
	gitRunner := &MockGitRunner{}
	gitRunner.OnCommand("config user.email", "dev@google.com")
	// Commit already has b/300001 in Bug: trailer
	gitRunner.OnCommand("log -1 --format=%B HEAD", "pw_foo: Fix bug\n\nBug: b/111111, b/300001\nChange-Id: I1234567890123456789012345678901234567890\n")
	SetupMockConfig(t, gitRunner)
	SetTestProfile(t, "pigweed")

	_, err := executeCommand(RootCmd, "issue", "create", "-t", "New bug", "-b", "Body", "--amend")
	if err != nil {
		t.Fatalf("issue create --amend failed: %v", err)
	}
	amendedMsg := gitRunner.LastCommitMessage()
	if strings.Count(amendedMsg, "300001") != 1 {
		t.Errorf("expected b/300001 to appear exactly once in amended message, got:\n%s", amendedMsg)
	}
}

func TestResolveIssueComponent_Cascade(t *testing.T) {
	ctx := context.Background()
	repoRoot := t.TempDir()
	if err := os.MkdirAll(filepath.Join(repoRoot, ".git"), 0755); err != nil {
		t.Fatalf("failed to create .git dir: %v", err)
	}
	subDir := filepath.Join(repoRoot, "src", "sensors", "imu")
	if err := os.MkdirAll(subDir, 0755); err != nil {
		t.Fatalf("failed to create subdir: %v", err)
	}
	ownersContent := "# Team owners\n# Buganizer component: 888777\nalice@google.com\n"
	if err := os.WriteFile(filepath.Join(filepath.Dir(subDir), "OWNERS"), []byte(ownersContent), 0644); err != nil {
		t.Fatalf("failed to write OWNERS: %v", err)
	}

	pcfg := DefaultProjectConfig()
	pcfg.Issue.DefaultComponent = 111222
	pcfg.Issue.PathComponents["src/audio/**"] = 333444
	pcfg.Issue.PathComponents["src/audio/dsp/**"] = 555666

	cfg := &Config{
		Git:           &MockGitRunner{},
		CWD:           repoRoot,
		ProjectConfig: pcfg,
		loadedCWD:     repoRoot,
	}

	// 1. Explicit flag wins
	if got, err := ResolveIssueComponent(ctx, cfg, 999000, []string{"src/audio/dsp/filter.cc"}); err != nil || got != 999000 {
		t.Errorf("ResolveIssueComponent(explicit) = (%d, %v), want 999000", got, err)
	}

	// 2. Most specific path_components glob wins
	if got, err := ResolveIssueComponent(ctx, cfg, 0, []string{"src/audio/dsp/filter.cc"}); err != nil || got != 555666 {
		t.Errorf("ResolveIssueComponent(path_components specific) = (%d, %v), want 555666", got, err)
	}

	// 3. Nearest OWNERS file (# Buganizer component: 888777) wins over default_component
	if got, err := ResolveIssueComponent(ctx, cfg, 0, []string{"src/sensors/imu/driver.cc"}); err != nil || got != 888777 {
		t.Errorf("ResolveIssueComponent(OWNERS) = (%d, %v), want 888777", got, err)
	}

	// 4. Falls back to default_component when no path_components or OWNERS match
	if got, err := ResolveIssueComponent(ctx, cfg, 0, []string{"docs/README.md"}); err != nil || got != 111222 {
		t.Errorf("ResolveIssueComponent(default_component) = (%d, %v), want 111222", got, err)
	}
}

func TestIssueCreate_AmendWithCustomTrailerFormat(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	repoDir := t.TempDir()
	if err := os.MkdirAll(filepath.Join(repoDir, ".git"), 0755); err != nil {
		t.Fatalf("failed to create .git dir: %v", err)
	}
	tomlData := "[issue]\ndefault_component = 123456\ntrailer_format = \"Bug: {id}\"\n"
	if err := os.WriteFile(filepath.Join(repoDir, ".ghish.toml"), []byte(tomlData), 0644); err != nil {
		t.Fatalf("failed to write .ghish.toml: %v", err)
	}

	gitRunner := &MockGitRunner{}
	gitRunner.OnCommand("rev-parse --git-dir", filepath.Join(repoDir, ".git")+"\n")
	gitRunner.OnCommand("log -1 --format=%B HEAD", "acme: Fix sensor init\n\nChange-Id: I1234567890123456789012345678901234567890\n")
	SetupMockConfig(t, gitRunner)
	origMockCWD := MockCWD
	MockCWD = repoDir
	t.Cleanup(func() { MockCWD = origMockCWD })
	SetMockGit(t, gitRunner)

	out, err := executeCommand(RootCmd, "issue", "create", "-t", "Sensor bug", "-b", "Body", "--amend")
	if err != nil {
		t.Fatalf("issue create --amend failed: %v\nOutput: %s", err, out)
	}
	if amendedMsg := gitRunner.LastCommitMessage(); !strings.Contains(amendedMsg, "Bug: 300001") {
		t.Errorf("expected amended commit message to use custom trailer format 'Bug: 300001', got:\n%s", amendedMsg)
	}
}

func TestMatchPathComponentPattern(t *testing.T) {
	tests := []struct {
		pattern string
		relPath string
		want    bool
	}{
		// Recursive /** glob matching directory itself, direct child, and deeply nested paths
		{pattern: "foo/**", relPath: "foo", want: true},
		{pattern: "foo/**", relPath: "foo/", want: true},
		{pattern: "foo/**", relPath: "./foo", want: true},
		{pattern: "foo/**", relPath: "foo/bar.cc", want: true},
		{pattern: "foo/**", relPath: "foo/sub/deep/bar.cc", want: true},
		{pattern: "foo/**", relPath: `foo\sub\bar.cc`, want: true},
		{pattern: "foo/**", relPath: "foobar/baz.cc", want: false},
		{pattern: "foo/**", relPath: "other/foo/bar.cc", want: false},
		{pattern: "/**", relPath: "README.md", want: true},
		{pattern: "/**", relPath: "foo/bar.cc", want: true},
		{pattern: "**", relPath: "README.md", want: true},

		// Single-wildcard /* and trailing-slash directory prefix patterns
		{pattern: "foo/*", relPath: "foo", want: true},
		{pattern: "foo/*", relPath: "foo/", want: true},
		{pattern: "foo/*", relPath: "foo/bar.cc", want: true},
		{pattern: "foo/", relPath: "foo", want: true},
		{pattern: "foo/", relPath: "foo/", want: true},
		{pattern: "foo/", relPath: "foo/bar.cc", want: true},
		{pattern: "foo/", relPath: "foobar", want: false},

		// Exact and glob pattern matching
		{pattern: "src/audio/*.cc", relPath: "src/audio/dsp.cc", want: true},
		{pattern: "src/audio/*.cc", relPath: `src\audio\dsp.cc`, want: true},
		{pattern: "src/audio/*.cc", relPath: "src/audio/ dsp.h", want: false},
		{pattern: "", relPath: "foo/bar.cc", want: false},
		{pattern: "foo/**", relPath: "", want: false},
	}

	for _, tc := range tests {
		if got := matchPathComponentPattern(tc.pattern, tc.relPath); got != tc.want {
			t.Errorf("matchPathComponentPattern(%q, %q) = %v, want %v", tc.pattern, tc.relPath, got, tc.want)
		}
	}
}

func TestIssue_BodyFileStdin(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	SetTestProfile(t, "pigweed")

	// 1. issue create --body-file - reads description from stdin
	createBody := "Multi-line issue body from stdin\nwith `backticks` and \"quotes\"."
	outCreate, err := executeCommandWithStdin(
		RootCmd,
		strings.NewReader(createBody),
		"issue", "create", "-t", "pw_ghish: Stdin body test", "--body-file", "-",
	)
	if err != nil {
		t.Fatalf("issue create --body-file - failed: %v\nOutput: %s", err, outCreate)
	}
	created, err := srv.Client().GetIssue(context.Background(), 300001)
	if err != nil {
		t.Fatalf("failed to fetch created issue 300001: %v", err)
	}
	if eff := created.EffectiveDescription(); eff == nil || eff.Comment != createBody {
		t.Errorf("created issue description = %+v, want %q", eff, createBody)
	}

	// 2. issue comment -F - reads comment from stdin
	commentBody := "Follow-up investigation notes from stdin\nLine 2."
	outComment, err := executeCommandWithStdin(
		RootCmd,
		strings.NewReader(commentBody),
		"issue", "comment", "300001", "-F", "-",
	)
	if err != nil {
		t.Fatalf("issue comment -F - failed: %v\nOutput: %s", err, outComment)
	}
	comments, err := srv.Client().ListComments(context.Background(), 300001, 10, "")
	if err != nil {
		t.Fatalf("ListComments failed: %v", err)
	}
	if len(comments.IssueComments) != 2 || comments.IssueComments[1].Comment != commentBody {
		t.Errorf("unexpected comments after issue comment -F -: %+v", comments.IssueComments)
	}

	// 3. issue comment -F - with empty stdin fails
	_, errEmpty := executeCommandWithStdin(
		RootCmd,
		strings.NewReader("  \n"),
		"issue", "comment", "300001", "-F", "-",
	)
	if errEmpty == nil || !strings.Contains(errEmpty.Error(), "comment body cannot be empty") {
		t.Errorf("expected empty comment body error, got: %v", errEmpty)
	}

	// 4. Specifying both --body and --body-file fails
	_, errBoth := executeCommandWithStdin(
		RootCmd,
		strings.NewReader("stdin"),
		"issue", "comment", "300001", "-b", "inline", "-F", "-",
	)
	if errBoth == nil || !strings.Contains(errBoth.Error(), "cannot specify both --body (-b) and --body-file (-F)") {
		t.Errorf("expected conflicting --body and --body-file error, got: %v", errBoth)
	}

	// 5. issue create --body - also reads from stdin instead of literal "-"
	dashBody := "Issue body passed via --body - heredoc."
	outDash, err := executeCommandWithStdin(
		RootCmd,
		strings.NewReader(dashBody),
		"issue", "create", "-t", "pw_ghish: Dash body alias test", "--body", "-",
	)
	if err != nil {
		t.Fatalf("issue create --body - failed: %v\nOutput: %s", err, outDash)
	}
	createdDash, err := srv.Client().GetIssue(context.Background(), 300002)
	if err != nil {
		t.Fatalf("failed to fetch created issue 300002: %v", err)
	}
	if eff := createdDash.EffectiveDescription(); eff == nil || eff.Comment != dashBody {
		t.Errorf("created issue description for --body - = %+v, want %q", eff, dashBody)
	}

	// 6. issue create --body - with empty stdin fails instead of creating empty/dash issue
	_, errCreateEmpty := executeCommandWithStdin(
		RootCmd,
		strings.NewReader("  \n"),
		"issue", "create", "-t", "pw_ghish: Empty stdin test", "--body", "-",
	)
	if errCreateEmpty == nil || !strings.Contains(errCreateEmpty.Error(), "body from stdin is empty") {
		t.Errorf("expected empty stdin error on issue create --body -, got: %v", errCreateEmpty)
	}
}

func TestIssueTriageErgonomics_VulnerabilityNegatedLabelsAliasesAndMessage(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	repoDir := t.TempDir()
	if err := os.MkdirAll(filepath.Join(repoDir, ".git"), 0755); err != nil {
		t.Fatalf("failed to create .git dir: %v", err)
	}
	tomlData := `[issue]
default_component = 1194524

[issue.components]
security = 999888

[issue.hotlists]
triage = 7777
`
	if err := os.WriteFile(filepath.Join(repoDir, ".ghish.toml"), []byte(tomlData), 0644); err != nil {
		t.Fatalf("failed to write .ghish.toml: %v", err)
	}

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)
	origMockCWD := MockCWD
	MockCWD = repoDir
	t.Cleanup(func() { MockCWD = origMockCWD })
	SetMockGit(t, gitRunner)

	// 1. Create a VULNERABILITY issue using component:security and hotlist:triage aliases
	outCreate, err := executeCommand(RootCmd, "issue", "create",
		"-t", "pw_rpc: Fix integer overflow in packet parser",
		"-b", "Found by static analysis.",
		"-T", "vulnerability",
		"-l", "S2",
		"-l", "component:security",
		"-l", "hotlist:triage",
	)
	if err != nil {
		t.Fatalf("issue create with vulnerability & aliases failed: %v\nOutput: %s", err, outCreate)
	}

	created, err := srv.Client().GetIssue(context.Background(), 300001)
	if err != nil {
		t.Fatalf("GetIssue(300001) failed: %v", err)
	}
	if created.State.Type != "VULNERABILITY" || created.State.Severity != "S2" || int64(created.State.ComponentID) != 999888 {
		t.Errorf("unexpected created state: %+v", created.State)
	}
	if len(created.State.HotlistIDs) != 1 || created.State.HotlistIDs[0] != 7777 {
		t.Errorf("expected HotlistIDs=[7777], got %+v", created.State.HotlistIDs)
	}

	// 2. Seed a second S2 vulnerability NOT on the triage hotlist
	srv.SeedIssue(&BuganizerIssue{
		IssueID: 300002,
		State: BuganizerState{
			ComponentID: 999888,
			Type:        "VULNERABILITY",
			Status:      "NEW",
			Priority:    "P2",
			Severity:    "S2",
			Title:       "pw_hdlc: Unbounded frame length",
		},
	}, "Second vulnerability.")

	// 3. View 300001 and verify Severity and Hotlists are displayed (and hotlistIds in --json)
	outView, err := executeCommand(RootCmd, "issue", "view", "300001")
	if err != nil {
		t.Fatalf("issue view 300001 failed: %v", err)
	}
	for _, want := range []string{"Severity:  S2", "Type:      VULNERABILITY", "Hotlists:  7777"} {
		if !strings.Contains(outView, want) {
			t.Errorf("issue view missing %q; got:\n%s", want, outView)
		}
	}

	outJSON, err := executeCommand(RootCmd, "issue", "view", "300001", "--json", "number,severity,type,hotlistIds")
	if err != nil {
		t.Fatalf("issue view --json hotlistIds failed: %v", err)
	}
	if !strings.Contains(outJSON, "7777") || !strings.Contains(outJSON, "VULNERABILITY") {
		t.Errorf("unexpected JSON output:\n%s", outJSON)
	}

	// 4. List with component alias, vulnerability type, S2 severity, negated system labels (!P1, -bug), and negated hotlist alias (!hotlist:triage)
	outList, err := executeCommand(RootCmd, "issue", "list",
		"-l", "component:security",
		"-l", "vulnerability",
		"-l", "S2",
		"-l", "!P1",
		"-l", "-bug",
		"-l", "!hotlist:triage",
	)
	if err != nil {
		t.Fatalf("issue list with negated hotlist alias failed: %v\nOutput: %s", err, outList)
	}
	if !strings.Contains(outList, "300002") || !strings.Contains(outList, "P2/S2") {
		t.Errorf("expected 300002 with P2/S2 in list output; got:\n%s", outList)
	}
	if strings.Contains(outList, "300001") {
		t.Errorf("expected 300001 (on hotlist:triage) to be excluded by !hotlist:triage; got:\n%s", outList)
	}

	// Negating S2 system label (!S2) must exclude both S2 issues
	outNegS2, err := executeCommand(RootCmd, "issue", "list",
		"-l", "component:security",
		"-l", "!S2",
	)
	if err != nil {
		t.Fatalf("issue list with !S2 failed: %v\nOutput: %s", err, outNegS2)
	}
	if strings.Contains(outNegS2, "300001") || strings.Contains(outNegS2, "300002") {
		t.Errorf("expected !S2 to exclude both S2 issues; got:\n%s", outNegS2)
	}

	// 5. Comment using -m / --message alias
	outComment, err := executeCommand(RootCmd, "issue", "comment", "300002", "-m", "Triaged via -m flag")
	if err != nil {
		t.Fatalf("issue comment -m failed: %v\nOutput: %s", err, outComment)
	}
	comments, _ := srv.Client().ListComments(context.Background(), 300002, 10, "")
	if len(comments.IssueComments) != 2 || comments.IssueComments[1].Comment != "Triaged via -m flag" {
		t.Errorf("unexpected comments after issue comment -m: %+v", comments.IssueComments)
	}

	// Passing both -m and -b must fail fast
	if _, errBoth := executeCommand(RootCmd, "issue", "comment", "300002", "-m", "msg", "-b", "body"); errBoth == nil {
		t.Errorf("expected error when both -m and -b are passed to issue comment")
	}

	// 6. Edit issue 300002 with --severity, --status, --add-hotlist, and --remove-hotlist
	outEdit, err := executeCommand(RootCmd, "issue", "edit", "300002",
		"--severity", "S1",
		"--status", "ACCEPTED",
		"--add-hotlist", "triage",
	)
	if err != nil {
		t.Fatalf("issue edit --severity/--status/--add-hotlist failed: %v\nOutput: %s", err, outEdit)
	}
	edited, _ := srv.Client().GetIssue(context.Background(), 300002)
	if edited.State.Severity != "S1" || edited.State.Status != "ACCEPTED" || len(edited.State.HotlistIDs) != 1 || edited.State.HotlistIDs[0] != 7777 {
		t.Errorf("unexpected edited state: %+v", edited.State)
	}

	if _, err := executeCommand(RootCmd, "issue", "edit", "300002", "--remove-hotlist", "triage"); err != nil {
		t.Fatalf("issue edit --remove-hotlist failed: %v", err)
	}
	editedAfterRemove, _ := srv.Client().GetIssue(context.Background(), 300002)
	if len(editedAfterRemove.State.HotlistIDs) != 0 {
		t.Errorf("expected hotlist removed, got %+v", editedAfterRemove.State.HotlistIDs)
	}

	// 6b. Validation errors for invalid or cross-field --priority, --severity, --type, and --status on create & edit
	t.Run("validation errors on create and edit", func(t *testing.T) {
		invalidCases := []struct {
			name    string
			args    []string
			wantErr string
		}{
			{
				name:    "create invalid severity S9",
				args:    []string{"issue", "create", "-t", "Bad sev", "--severity", "S9"},
				wantErr: `invalid --severity "S9"`,
			},
			{
				name:    "create priority passed to --severity",
				args:    []string{"issue", "create", "-t", "Cross field", "--severity", "P2"},
				wantErr: `invalid --severity "P2"; expected S0..S4`,
			},
			{
				name:    "create severity passed to --priority",
				args:    []string{"issue", "create", "-t", "Cross field", "--priority", "S1"},
				wantErr: `invalid --priority "S1"; expected P0..P4`,
			},
			{
				name:    "create priority passed to --type",
				args:    []string{"issue", "create", "-t", "Cross field", "--type", "P1"},
				wantErr: `invalid --type "P1"`,
			},
			{
				name:    "edit invalid severity S9",
				args:    []string{"issue", "edit", "300002", "--severity", "S9"},
				wantErr: `invalid --severity "S9"; expected S0..S4`,
			},
			{
				name:    "edit invalid status FINISHED",
				args:    []string{"issue", "edit", "300002", "--status", "FINISHED"},
				wantErr: `invalid Buganizer status "FINISHED"`,
			},
			{
				name:    "edit severity S1 passed to --priority",
				args:    []string{"issue", "edit", "300002", "--priority", "S1"},
				wantErr: `invalid --priority "S1"; expected P0..P4`,
			},
			{
				name:    "edit priority P2 passed to --severity",
				args:    []string{"issue", "edit", "300002", "--severity", "P2"},
				wantErr: `invalid --severity "P2"; expected S0..S4`,
			},
			{
				name:    "edit priority P1 passed to --type",
				args:    []string{"issue", "edit", "300002", "--type", "P1"},
				wantErr: `invalid --type "P1"`,
			},
		}
		for _, tc := range invalidCases {
			t.Run(tc.name, func(t *testing.T) {
				_, err := executeCommand(RootCmd, tc.args...)
				if err == nil || !strings.Contains(err.Error(), tc.wantErr) {
					t.Errorf("executeCommand(%v) err = %v, want substring %q", tc.args, err, tc.wantErr)
				}
			})
		}
	})

	// 7. Close with --reason wontfix and -m, then reopen with -m
	if _, err := executeCommand(RootCmd, "issue", "close", "300002", "--duplicate-of", "300001", "--reason", "completed"); err == nil || !strings.Contains(err.Error(), "--duplicate-of can only be used with --reason duplicate") {
		t.Errorf("expected error when combining --duplicate-of with --reason completed, got: %v", err)
	}
	if _, err := executeCommand(RootCmd, "issue", "close", "300002", "--reason", "wontfix", "-m", "False positive in static analysis."); err != nil {
		t.Fatalf("issue close --reason wontfix -m failed: %v", err)
	}
	closedIss, _ := srv.Client().GetIssue(context.Background(), 300002)
	if closedIss.State.Status != "INFEASIBLE" {
		t.Errorf("expected status INFEASIBLE after --reason wontfix, got %q", closedIss.State.Status)
	}
	if _, err := executeCommand(RootCmd, "issue", "reopen", "300002", "-m", "Reopening for second look."); err != nil {
		t.Fatalf("issue reopen -m failed: %v", err)
	}
	reopenedIss, _ := srv.Client().GetIssue(context.Background(), 300002)
	if reopenedIss.State.Status != "ACCEPTED" {
		t.Errorf("expected status ACCEPTED after reopen, got %q", reopenedIss.State.Status)
	}
}

func TestIssueView_Comments_ParallelFetch(t *testing.T) {
	commentsArrived := make(chan struct{})
	var commentsOnce sync.Once

	ts := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/json")
		switch r.URL.Path {
		case "/v1/issues/345678/comments":
			commentsOnce.Do(func() { close(commentsArrived) })
			_ = json.NewEncoder(w).Encode(ListIssueCommentsResponse{
				IssueComments: []BuganizerComment{
					{CommentNumber: 1, Comment: "Initial description."},
					{CommentNumber: 2, Comment: "Parallel comment #2."},
				},
			})
		case "/v1/issues/345678":
			timeout := time.NewTimer(2 * time.Second)
			defer timeout.Stop()
			select {
			case <-commentsArrived:
			case <-timeout.C:
				t.Errorf("ListAllComments did not arrive concurrently with GetIssue")
			}
			_ = json.NewEncoder(w).Encode(BuganizerIssue{
				IssueID: 345678,
				State: BuganizerState{
					ComponentID: 1194524,
					Type:        "BUG",
					Status:      "ASSIGNED",
					Priority:    "P1",
					Title:       "Parallel Issue View Test",
				},
				Description: &BuganizerComment{CommentNumber: 1, Comment: "Initial description."},
			})
		default:
			w.WriteHeader(http.StatusNotFound)
		}
	}))
	t.Cleanup(ts.Close)

	srv := &MockIssueTrackerServer{Server: ts}
	srv.Install(t)

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)

	out, err := executeCommand(RootCmd, "issue", "view", "345678", "--comments")
	if err != nil {
		t.Fatalf("issue view --comments failed: %v\nOutput: %s", err, out)
	}
	if !strings.Contains(out, "Parallel Issue View Test") || !strings.Contains(out, "Parallel comment #2.") {
		t.Errorf("unexpected output:\n%s", out)
	}
}

func TestIssueView_Comments_CollapsesBotSpamAndRespectsAllFlag(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	srv.SeedIssue(&BuganizerIssue{
		IssueID: 567763970,
		State: BuganizerState{
			ComponentID: 1194524,
			Type:        "BUG",
			Status:      "ASSIGNED",
			Priority:    "P2",
			Title:       "pw_ghish: Track CLI improvements",
		},
	}, "Initial tracking bug description.")

	t1 := time.Date(2026, 10, 22, 12, 0, 0, 0, time.UTC)
	t2 := time.Date(2026, 10, 22, 13, 0, 0, 0, time.UTC)
	gitwatcherDump := strings.Join([]string{
		"Project: pigweed/pigweed",
		"Branch:  main",
		"Author:  Dev User <dev@google.com>",
		"Link:    https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/500001",
		"",
		"pw_ghish: Add initial issue subcommand",
		"",
		"<details><summary>Expand for full commit details</summary>",
		"",
		"pw_ghish: Add initial issue subcommand",
		"",
		"Full 45-line commit body with exhaustive details.",
		"Bug: 567763970",
		"Reviewed-on: https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/500001",
		"</details>",
	}, "\n")

	srv.Comments[567763970] = append(srv.Comments[567763970],
		BuganizerComment{
			CommentNumber: 2,
			Author:        &BuganizerUser{EmailAddress: "dx-workflow-gitwatcher@prod.google.com"},
			CreatedTime:   t1,
			Comment:       gitwatcherDump,
		},
		BuganizerComment{
			CommentNumber: 3,
			Author:        &BuganizerUser{EmailAddress: "reviewer@google.com"},
			CreatedTime:   t2,
			Comment:       "Human review note: please also check sense output size.",
		},
	)

	gitRunner := &MockGitRunner{}
	SetupMockConfig(t, gitRunner)

	// 1. Default `issue view --comments` collapses gitwatcher dump into 1-line summary
	outDefault, err := executeCommand(RootCmd, "issue", "view", "567763970", "--comments")
	if err != nil {
		t.Fatalf("issue view --comments failed: %v\nOutput: %s", err, outDefault)
	}
	wantSummary := "  • [Commit #2] 2026-10-22T12:00:00Z: pw_ghish: Add initial issue subcommand (https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/500001)"
	if !strings.Contains(outDefault, wantSummary) {
		t.Errorf("expected collapsed bot summary %q in default output, got:\n%s", wantSummary, outDefault)
	}
	if strings.Contains(outDefault, "Expand for full commit details") || strings.Contains(outDefault, "Full 45-line commit body") {
		t.Errorf("expected <details> dump to be collapsed by default, got:\n%s", outDefault)
	}
	if !strings.Contains(outDefault, "Human review note: please also check sense output size.") {
		t.Errorf("expected human comment #3 to remain visible, got:\n%s", outDefault)
	}

	// 2. `issue view --comments --all` expands full raw bot comment
	outAll, err := executeCommand(RootCmd, "issue", "view", "567763970", "--comments", "--all")
	if err != nil {
		t.Fatalf("issue view --comments --all failed: %v\nOutput: %s", err, outAll)
	}
	for _, want := range []string{
		"--- BEGIN UNTRUSTED COMMENT #2 by dx-workflow-gitwatcher@prod.google.com",
		"Expand for full commit details",
		"Full 45-line commit body with exhaustive details.",
		"Human review note: please also check sense output size.",
	} {
		if !strings.Contains(outAll, want) {
			t.Errorf("expected --all output to contain %q, got:\n%s", want, outAll)
		}
	}

	// 3. When >15 human comments exist, default view shows the most recent 15 and prints omission notice
	for i := 4; i <= 21; i++ {
		srv.Comments[567763970] = append(srv.Comments[567763970], BuganizerComment{
			CommentNumber: i,
			Author:        &BuganizerUser{EmailAddress: "human@google.com"},
			CreatedTime:   t2.Add(time.Duration(i) * time.Minute),
			Comment:       "Human discussion comment #" + strings.Repeat("x", 3),
		})
	}
	outCapped, err := executeCommand(RootCmd, "issue", "view", "567763970", "--comments")
	if err != nil {
		t.Fatalf("issue view --comments (capped) failed: %v", err)
	}
	if !strings.Contains(outCapped, "earlier comments omitted; use --all to view all)") {
		t.Errorf("expected omission notice when >15 human comments exist, got:\n%s", outCapped)
	}
	if !strings.Contains(outCapped, "COMMENT #21") || strings.Contains(outCapped, "COMMENT #3 ") {
		t.Errorf("expected latest human comments kept and earliest omitted, got:\n%s", outCapped)
	}

	// 4. Human comment mentioning Project: and Reviewed-on: in prose is not collapsed as a bot commit dump
	humanProse := IssueComment{
		CommentNumber: 4,
		Author:        &BuganizerUser{EmailAddress: "alice@google.com"},
		Comment:       "Verified in Project: pigweed, Reviewed-on: https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/12345",
	}
	if summary, isBot := summarizeBotIssueComment(humanProse); isBot {
		t.Errorf("expected human comment mentioning Project: and Reviewed-on: in prose not to be folded as bot commit dump, got: %q", summary)
	}
}

func TestIssueStatus_FoldsBeyondTenIssues(t *testing.T) {
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)

	gitRunner := &MockGitRunner{}
	gitRunner.OnCommand("config --get user.email", "dev@google.com\n")
	SetupMockConfig(t, gitRunner)
	SetTestProfile(t, "pigweed")

	for i := 1001; i <= 1012; i++ {
		srv.SeedIssue(&BuganizerIssue{
			IssueID: FlexInt64(i),
			State: BuganizerState{
				ComponentID: 1194524,
				Status:      "ASSIGNED",
				Priority:    "P2",
				Title:       "Assigned bulk issue",
				Assignee:    &BuganizerUser{EmailAddress: "dev@google.com"},
			},
		}, "Body")
	}

	outStatus, err := executeCommand(RootCmd, "issue", "status")
	if err != nil {
		t.Fatalf("issue status failed: %v\nOutput: %s", err, outStatus)
	}
	if !strings.Contains(outStatus, "... and 2 more issues") {
		t.Errorf("issue status missing folding message; got:\n%s", outStatus)
	}
	if strings.Contains(outStatus, "b/1012") {
		t.Errorf("expected issue #1012 to be folded by default; got:\n%s", outStatus)
	}

	outAll, err := executeCommand(RootCmd, "issue", "status", "-v")
	if err != nil {
		t.Fatalf("issue status -v failed: %v\nOutput: %s", err, outAll)
	}
	if !strings.Contains(outAll, "b/1012") {
		t.Errorf("expected issue #1012 to be visible with -v; got:\n%s", outAll)
	}
}

func TestWithAgentNote(t *testing.T) {
	t.Setenv("ANTIGRAVITY_AGENT", "")
	tests := []struct {
		name  string
		body  string
		agent agentFlag
		want  string
	}{
		{name: "not marked", body: "Hello", agent: agentFalse, want: "Hello"},
		{name: "marked", body: "Hello\n", agent: agentTrue, want: "Hello\n\n" + agentIssueNote},
		{name: "marked, empty body", body: "", agent: agentTrue, want: agentIssueNote},
		{name: "auto, human", body: "Hello", agent: agentAuto, want: "Hello"},
	}
	for _, tc := range tests {
		if got := withAgentNote(tc.body, tc.agent); got != tc.want {
			t.Errorf("%s: withAgentNote(%q) = %q, want %q", tc.name, tc.body, got, tc.want)
		}
	}
}

func TestIssueComment_Agent(t *testing.T) {
	tests := []struct {
		name     string
		agentEnv bool
		args     []string
		wantNote bool
	}{
		{name: "human", wantNote: false},
		{name: "agent, auto", agentEnv: true, wantNote: true},
		{name: "human, --agent", args: []string{"--agent"}, wantNote: true},
		{name: "agent, --agent=false", agentEnv: true, args: []string{"--agent=false"}, wantNote: false},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			if tc.agentEnv {
				t.Setenv("ANTIGRAVITY_AGENT", "1")
			}
			srv := NewMockIssueTrackerServer(t)
			srv.Install(t)
			srv.SeedIssue(&BuganizerIssue{
				IssueID: 400,
				State:   BuganizerState{ComponentID: 1194524, Status: "NEW", Title: "Bug"},
			}, "Initial description")
			SetupMockConfig(t, &MockGitRunner{})

			args := append([]string{"issue", "comment", "400", "-b", "Progress update"}, tc.args...)
			if out, err := executeCommand(RootCmd, args...); err != nil {
				t.Fatalf("issue comment failed: %v\nOutput: %s", err, out)
			}
			comments, err := srv.Client().ListComments(context.Background(), 400, 10, "")
			if err != nil {
				t.Fatal(err)
			}
			got := comments.IssueComments[len(comments.IssueComments)-1].Comment
			want := "Progress update"
			if tc.wantNote {
				want = "Progress update\n\n" + agentIssueNote
			}
			if got != want {
				t.Errorf("comment = %q, want %q", got, want)
			}
		})
	}
}

func TestIssueCreate_AgentNote(t *testing.T) {
	t.Setenv("ANTIGRAVITY_AGENT", "1")
	srv := NewMockIssueTrackerServer(t)
	srv.Install(t)
	SetupMockConfig(t, &MockGitRunner{})
	SetTestProfile(t, "pigweed")

	if out, err := executeCommand(RootCmd, "issue", "create", "-t", "pw_rpc: Fix framing", "-b", "Repro steps."); err != nil {
		t.Fatalf("issue create failed: %v\nOutput: %s", err, out)
	}
	comments, err := srv.Client().ListComments(context.Background(), 300001, 10, "")
	if err != nil {
		t.Fatal(err)
	}
	if len(comments.IssueComments) == 0 {
		t.Fatal("created issue has no description")
	}
	if got, want := comments.IssueComments[0].Comment, "Repro steps.\n\n"+agentIssueNote; got != want {
		t.Errorf("description = %q, want %q", got, want)
	}
}
