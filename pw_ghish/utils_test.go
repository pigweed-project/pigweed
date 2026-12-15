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
	"fmt"
	"io"
	"os"
	"path/filepath"
	"reflect"
	"regexp"
	"strings"
	"testing"

	"github.com/spf13/cobra"
)

func mockCmdWithGit(ctx context.Context, mockGit *MockGitRunner) *cobra.Command {
	cmd := &cobra.Command{}
	cmd.SetContext(ctx)
	SetConfig(cmd, &Config{Git: mockGit})
	return cmd
}

func TestParseChangeAndRevision(t *testing.T) {
	tests := []struct {
		input      string
		wantChange string
		wantRev    string
	}{
		{
			input:      "12345",
			wantChange: "12345",
			wantRev:    "current",
		},
		{
			input:      "12345/3",
			wantChange: "12345",
			wantRev:    "3",
		},
		{
			input:      "12345/",
			wantChange: "12345",
			wantRev:    "current",
		},
		{
			input:      "my-project~branch~I1234567890/2",
			wantChange: "my-project~branch~I1234567890",
			wantRev:    "2",
		},
		{
			input:      "https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/472267/3",
			wantChange: "472267",
			wantRev:    "3",
		},
		{
			input:      "https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/472267/3/",
			wantChange: "472267",
			wantRev:    "3",
		},
		{
			input:      "https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/472267/3?tab=comments#message-1",
			wantChange: "472267",
			wantRev:    "3",
		},
		{
			input:      "https://pigweed-review.googlesource.com/+/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "https://pigweed-review.googlesource.com/+/472267/2",
			wantChange: "472267",
			wantRev:    "2",
		},
		{
			input:      "https://pigweed-review.googlesource.com/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "https://pigweed-review.googlesource.com/472267/4",
			wantChange: "472267",
			wantRev:    "4",
		},
		{
			input:      "https://pigweed-review.googlesource.com/changes/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "https://pigweed-review.googlesource.com/changes/472267/revisions/4",
			wantChange: "472267",
			wantRev:    "4",
		},
		{
			input:      "pwrev/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "pwrev/472267/5",
			wantChange: "472267",
			wantRev:    "5",
		},
		{
			input:      "https://pwrev.dev/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "pwrev.dev/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "pwrev.dev/i/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "https://pwrev.dev/i/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "fxrev/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "fxrev.dev/i/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "https://fxrev.dev/i/472267/3",
			wantChange: "472267",
			wantRev:    "3",
		},
		{
			input:      "crrev.com/c/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "crrev.com/i/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "cl/472267",
			wantChange: "472267",
			wantRev:    "current",
		},
		{
			input:      "cl/472267/2",
			wantChange: "472267",
			wantRev:    "2",
		},
		{
			input:      "change-472267",
			wantChange: "472267",
			wantRev:    "current",
		},
	}

	for _, tt := range tests {
		t.Run(tt.input, func(t *testing.T) {
			gotChange, gotRev := ParseChangeAndRevision(tt.input)
			if gotChange != tt.wantChange || gotRev != tt.wantRev {
				t.Errorf("ParseChangeAndRevision(%q) = (%q, %q), want (%q, %q)",
					tt.input, gotChange, gotRev, tt.wantChange, tt.wantRev)
			}
		})
	}
}

func TestParseChangeTarget(t *testing.T) {
	tests := []struct {
		input string
		want  ParsedChangeTarget
	}{
		{
			input: "472267/3",
			want:  ParsedChangeTarget{ChangeID: "472267", Revision: "3"},
		},
		{
			input: "https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/472267/3",
			want: ParsedChangeTarget{
				Host:     "pigweed-review.googlesource.com",
				Project:  "pigweed/pigweed",
				ChangeID: "472267",
				Revision: "3",
			},
		},
		{
			input: "https://fuchsia-review.googlesource.com/#/c/fuchsia/+/12345/2",
			want: ParsedChangeTarget{
				Host:     "fuchsia-review.googlesource.com",
				Project:  "fuchsia",
				ChangeID: "12345",
				Revision: "2",
			},
		},
		{
			input: "https://foo-internal-review" + gobCorpDomainSuffix + "/c/bar/baz/+/98765/1",
			want: ParsedChangeTarget{
				Host:     "foo-internal-review.googlesource.com",
				Project:  "bar/baz",
				ChangeID: "98765",
				Revision: "1",
			},
		},
		{
			input: "https://pigweed-review.googlesource.com/+/472267/2",
			want: ParsedChangeTarget{
				Host:     "pigweed-review.googlesource.com",
				ChangeID: "472267",
				Revision: "2",
			},
		},
		{
			input: "https://pigweed-review.googlesource.com/changes/472267/revisions/4",
			want: ParsedChangeTarget{
				Host:     "pigweed-review.googlesource.com",
				ChangeID: "472267",
				Revision: "4",
			},
		},
		{
			input: "https://fuchsia-review.googlesource.com/c/12345",
			want: ParsedChangeTarget{
				Host:     "fuchsia-review.googlesource.com",
				ChangeID: "12345",
				Revision: "current",
			},
		},
		{
			input: "https://fuchsia-review.googlesource.com/c/12345/2/",
			want: ParsedChangeTarget{
				Host:     "fuchsia-review.googlesource.com",
				ChangeID: "12345",
				Revision: "2",
			},
		},
		{
			input: "https://fuchsia-review.googlesource.com/#/c/12345",
			want: ParsedChangeTarget{
				Host:     "fuchsia-review.googlesource.com",
				ChangeID: "12345",
				Revision: "current",
			},
		},
		{
			input: "pwrev/472267/5",
			want: ParsedChangeTarget{
				Host:     "pigweed-review.googlesource.com",
				ChangeID: "472267",
				Revision: "5",
			},
		},
		{
			input: "pwrev.dev/472267",
			want: ParsedChangeTarget{
				Host:     "pigweed-review.googlesource.com",
				ChangeID: "472267",
				Revision: "current",
			},
		},
		{
			input: "pwrev.dev/i/472267/2",
			want: ParsedChangeTarget{
				Host:     "pigweed-internal-review.googlesource.com",
				ChangeID: "472267",
				Revision: "2",
			},
		},
		{
			input: "fxrev/12345/3",
			want: ParsedChangeTarget{
				Host:     "fuchsia-review.googlesource.com",
				ChangeID: "12345",
				Revision: "3",
			},
		},
		{
			input: "fxr/12345",
			want: ParsedChangeTarget{
				Host:     "fuchsia-review.googlesource.com",
				ChangeID: "12345",
				Revision: "current",
			},
		},
		{
			input: "fxrev.dev/i/12345/2",
			want: ParsedChangeTarget{
				Host:     "turquoise-internal-review.googlesource.com",
				ChangeID: "12345",
				Revision: "2",
			},
		},
		{
			input: "fxr/i/12345",
			want: ParsedChangeTarget{
				Host:     "turquoise-internal-review.googlesource.com",
				ChangeID: "12345",
				Revision: "current",
			},
		},
		{
			input: "go/tqr/12345/2",
			want: ParsedChangeTarget{
				Host:     "turquoise-internal-review.googlesource.com",
				ChangeID: "12345",
				Revision: "2",
			},
		},
		{
			input: "ag/99999/4",
			want: ParsedChangeTarget{
				Host:     "googleplex-android-review.googlesource.com",
				ChangeID: "99999",
				Revision: "4",
			},
		},
		{
			input: "aosp/88888",
			want: ParsedChangeTarget{
				Host:     "android-review.googlesource.com",
				ChangeID: "88888",
				Revision: "current",
			},
		},
		{
			input: "crrev.com/c/77777/2",
			want: ParsedChangeTarget{
				Host:     "chromium-review.googlesource.com",
				ChangeID: "77777",
				Revision: "2",
			},
		},
		{
			input: "crrev.com/i/66666",
			want: ParsedChangeTarget{
				Host:     "chrome-internal-review.googlesource.com",
				ChangeID: "66666",
				Revision: "current",
			},
		},
		{
			input: "go/pwrev/12345/2",
			want: ParsedChangeTarget{
				Host:     "pigweed-review.googlesource.com",
				ChangeID: "12345",
				Revision: "2",
			},
		},
		{
			input: "http://go/pwrev/i/99999",
			want: ParsedChangeTarget{
				Host:     "pigweed-internal-review.googlesource.com",
				ChangeID: "99999",
				Revision: "current",
			},
		},
		{
			input: "https://goto.google.com/fxr/88888/3",
			want: ParsedChangeTarget{
				Host:     "fuchsia-review.googlesource.com",
				ChangeID: "88888",
				Revision: "3",
			},
		},
		{
			input: "https://pigweed-review.googlesource.com/#!/c/pigweed/pigweed/+/12345/4",
			want: ParsedChangeTarget{
				Host:     "pigweed-review.googlesource.com",
				Project:  "pigweed/pigweed",
				ChangeID: "12345",
				Revision: "4",
			},
		},
		{
			input: "go/cl/12345",
			want: ParsedChangeTarget{
				ChangeID: "12345",
				Revision: "current",
			},
		},
		{
			input: "http://go/cl/12345/2",
			want: ParsedChangeTarget{
				ChangeID: "12345",
				Revision: "2",
			},
		},
	}

	for _, tt := range tests {
		t.Run(tt.input, func(t *testing.T) {
			got := ParseChangeTarget(tt.input)
			if got != tt.want {
				t.Errorf("ParseChangeTarget(%q) = %+v, want %+v", tt.input, got, tt.want)
			}
		})
	}
}

func TestHasChangeID(t *testing.T) {
	tests := []struct {
		desc string
		msg  string
		want bool
	}{
		{
			desc: "valid change ID in footer",
			msg:  "Commit subject\n\nCommit description.\n\nChange-Id: I0123456789abcdef0123456789abcdef01234567\n",
			want: true,
		},
		{
			desc: "valid change ID without trailing newline",
			msg:  "Commit subject\n\nChange-Id: I0123456789abcdef0123456789abcdef01234567",
			want: true,
		},
		{
			desc: "missing change ID",
			msg:  "Commit subject\n\nCommit description.\n",
			want: false,
		},
		{
			desc: "malformed change ID (too short)",
			msg:  "Commit subject\n\nChange-Id: I12345\n",
			want: false,
		},
		{
			desc: "malformed change ID (no leading I)",
			msg:  "Commit subject\n\nChange-Id: 0123456789abcdef0123456789abcdef01234567\n",
			want: false,
		},
	}

	for _, tt := range tests {
		t.Run(tt.desc, func(t *testing.T) {
			got := HasChangeID(tt.msg)
			if got != tt.want {
				t.Errorf("HasChangeID() = %v, want %v for %q", got, tt.want, tt.msg)
			}
		})
	}
}

func TestExtractChangeID(t *testing.T) {
	tests := []struct {
		desc string
		msg  string
		want string
	}{
		{
			desc: "valid change ID in footer",
			msg:  "Commit subject\n\nCommit description.\n\nChange-Id: I0123456789abcdef0123456789abcdef01234567\n",
			want: "I0123456789abcdef0123456789abcdef01234567",
		},
		{
			desc: "missing change ID",
			msg:  "Commit subject\n\nCommit description.\n",
			want: "",
		},
		{
			desc: "malformed change ID",
			msg:  "Change-Id: I12345\n",
			want: "",
		},
	}
	for _, tt := range tests {
		t.Run(tt.desc, func(t *testing.T) {
			if got := ExtractChangeID(tt.msg); got != tt.want {
				t.Errorf("ExtractChangeID() = %q, want %q", got, tt.want)
			}
		})
	}
}

func TestEnsureChangeID(t *testing.T) {
	tests := []struct {
		name            string
		nilCfg          bool
		nilGit          bool
		noVerify        bool
		setupGit        func(m *MockGitRunner)
		wantErrContains []string
		wantAmendPrefix string
		wantMsgRe       string
	}{
		{
			name:            "nil config",
			nilCfg:          true,
			wantErrContains: []string{"git runner not initialized"},
		},
		{
			name:            "nil git runner",
			nilGit:          true,
			wantErrContains: []string{"git runner not initialized"},
		},
		{
			name: "already has valid Change-Id",
			setupGit: func(m *MockGitRunner) {
				m.WithCommit("Commit subject\n\nChange-Id: I0123456789abcdef0123456789abcdef01234567\n")
			},
		},
		{
			name: "empty commit message returns error",
			setupGit: func(m *MockGitRunner) {
				m.WithCommit("")
			},
			wantErrContains: []string{"missing required Gerrit Change-Id"},
		},
		{
			name: "HeadCommitMessage error returns error",
			setupGit: func(m *MockGitRunner) {
				m.OnError("log -1 --format=%B", fmt.Errorf("git log failed"))
			},
			wantErrContains: []string{"failed to get HEAD commit message", "git log failed"},
		},
		{
			name: "malformed Change-Id returns error without amending",
			setupGit: func(m *MockGitRunner) {
				m.WithCommit("pw_foo: Hand-rolled Change-Id\n\nChange-Id: I12345\n")
			},
			wantErrContains: []string{
				`in HEAD commit message: expected "I" followed by 40 hex digits`,
				"./gh pr push",
			},
		},
		{
			name: "blocked when HEAD is remote tip",
			setupGit: func(m *MockGitRunner) {
				m.WithCommit("Subject without change id\n").
					OnCommand("for-each-ref --points-at=HEAD --format=%(refname) refs/remotes/", "refs/remotes/origin/main\n")
			},
			wantErrContains: []string{"cannot amend HEAD commit", "refs/remotes/origin/main"},
		},
		{
			name: "amend failure returns error",
			setupGit: func(m *MockGitRunner) {
				m.WithCommit("Commit subject without change ID\n\nBody.\n").
					OnError("commit --amend", fmt.Errorf("amend failed"))
			},
			wantErrContains: []string{"failed to amend commit with Change-Id"},
		},
		{
			name: "injects Change-Id with noVerify=false",
			setupGit: func(m *MockGitRunner) {
				m.WithCommit("pw_foo: Subject without Change-Id\n\nBug: b/567763970\n")
			},
			wantAmendPrefix: "commit --amend --only --allow-empty -F ",
			wantMsgRe:       `^pw_foo: Subject without Change-Id\n\nBug: b/567763970\nChange-Id: I[0-9a-f]{40}\n$`,
		},
		{
			name:     "injects Change-Id with noVerify=true",
			noVerify: true,
			setupGit: func(m *MockGitRunner) {
				m.WithCommit("pw_foo: Subject without Change-Id\n\nBug: b/567763970\n")
			},
			wantAmendPrefix: "commit --amend --only --allow-empty --no-verify -F ",
			wantMsgRe:       `^pw_foo: Subject without Change-Id\n\nBug: b/567763970\nChange-Id: I[0-9a-f]{40}\n$`,
		},
		{
			name: "autosquash fixup HEAD returns error without amending",
			setupGit: func(m *MockGitRunner) {
				m.WithCommit("\nfixup! pw_foo: Fix bar\n")
			},
			wantErrContains: []string{
				"HEAD commit \"fixup! pw_foo: Fix bar\" is a fixup!/squash!/amend! commit, which gets no Change-Id.",
				"git rebase -i --autosquash <base>",
			},
		},
		{
			name: "autosquash squash HEAD returns error without amending",
			setupGit: func(m *MockGitRunner) {
				m.WithCommit("squash! pw_foo: Fix bar\n")
			},
			wantErrContains: []string{"is a fixup!/squash!/amend! commit"},
		},
		{
			name: "autosquash amend HEAD returns error without amending",
			setupGit: func(m *MockGitRunner) {
				m.WithCommit("amend! pw_foo: Fix bar\n")
			},
			wantErrContains: []string{"is a fixup!/squash!/amend! commit"},
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			var cfg *Config
			var mockGit *MockGitRunner
			if !tc.nilCfg {
				cfg = &Config{Host: "pigweed-review.googlesource.com"}
				if !tc.nilGit {
					mockGit = &MockGitRunner{}
					if tc.setupGit != nil {
						tc.setupGit(mockGit)
					}
					cfg.Git = mockGit
				}
			}

			var outBuf, errBuf bytes.Buffer
			err := EnsureChangeID(t.Context(), cfg, tc.noVerify, &outBuf, &errBuf)
			if len(tc.wantErrContains) > 0 {
				if err == nil {
					t.Fatalf("expected error containing %v, got nil", tc.wantErrContains)
				}
				for _, sub := range tc.wantErrContains {
					if !strings.Contains(err.Error(), sub) {
						t.Errorf("error %q missing %q", err.Error(), sub)
					}
				}
				return
			}
			if err != nil {
				t.Fatalf("EnsureChangeID() unexpected error: %v", err)
			}
			if tc.wantAmendPrefix == "" {
				if mockGit.HasCall("commit --amend") {
					t.Errorf("unexpected git commit --amend call: %v", mockGit.Calls)
				}
				return
			}
			if !mockGit.HasCall(tc.wantAmendPrefix) {
				t.Errorf("expected %q call, got: %v", tc.wantAmendPrefix, mockGit.Calls)
			}
			if !strings.Contains(errBuf.String(), "missing a Gerrit Change-Id footer") {
				t.Errorf("stderr = %q, want missing Change-Id notice", errBuf.String())
			}
			if !strings.Contains(outBuf.String(), "Successfully amended HEAD commit with Change-Id.") {
				t.Errorf("stdout = %q, want amend confirmation", outBuf.String())
			}
			if updated := mockGit.LastCommitMessage(); !regexp.MustCompile(tc.wantMsgRe).MatchString(updated) {
				t.Errorf("amended message = %q, want match for %q", updated, tc.wantMsgRe)
			}
		})
	}
}

func TestCountCommitsAhead(t *testing.T) {
	ctx := context.Background()

	t.Run("single commit", func(t *testing.T) {
		mockGit := &MockGitRunner{
			RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
				if len(args) >= 2 && args[0] == "rev-list" && args[1] == "--count" {
					stdout.Write([]byte("1\n"))
					return nil
				}
				return nil
			},
		}
		count, err := CountCommitsAhead(ctx, mockGit, "main")
		if err != nil {
			t.Fatalf("Unexpected error: %v", err)
		}
		if count != 1 {
			t.Errorf("got %d, want 1", count)
		}
	})

	t.Run("multiple commits (50)", func(t *testing.T) {
		mockGit := &MockGitRunner{
			RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
				if len(args) >= 2 && args[0] == "rev-list" && args[1] == "--count" {
					stdout.Write([]byte("50\n"))
					return nil
				}
				return nil
			},
		}
		count, err := CountCommitsAhead(ctx, mockGit, "main")
		if err != nil {
			t.Fatalf("Unexpected error: %v", err)
		}
		if count != 50 {
			t.Errorf("got %d, want 50", count)
		}
	})

	t.Run("remote branch does not exist", func(t *testing.T) {
		mockGit := &MockGitRunner{
			RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
				if len(args) >= 2 && args[0] == "rev-parse" && args[1] == "--verify" {
					return fmt.Errorf("fatal: Needed a single revision")
				}
				return nil
			},
		}
		count, err := CountCommitsAhead(ctx, mockGit, "nonexistent")
		if err == nil {
			t.Fatal("Expected error when remote branch does not exist, got nil")
		}
		if count != 0 {
			t.Errorf("got %d, want 0", count)
		}
	})

	t.Run("nil git runner", func(t *testing.T) {
		count, err := CountCommitsAhead(ctx, nil, "main")
		if err == nil {
			t.Fatal("Expected error with nil git runner, got nil")
		}
		if count != 0 {
			t.Errorf("got %d, want 0", count)
		}
	})

	t.Run("empty branch name", func(t *testing.T) {
		mockGit := &MockGitRunner{}
		_, err := CountCommitsAhead(ctx, mockGit, "")
		if err == nil {
			t.Fatal("Expected error with empty branch name, got nil")
		}
	})
}

func TestIsChangeIdentifier(t *testing.T) {
	tests := []struct {
		input string
		want  bool
	}{
		{"472267", true},
		{"472267/13", true},
		{"Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e", true},
		{"I1234567890abcdef1234567890abcdef12345678/2", true},
		{"https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/472267", true},
		{"https://pigweed-review.googlesource.com/+/472267/2", true},
		{"pwrev/472267", true},
		{"pwrev/472267/3", true},
		{"pwrev.dev/472267", true},
		{"pwrev.dev/i/472267/2", true},
		{"fxrev/12345", true},
		{"fxr/12345/2", true},
		{"fxrev.dev/i/12345", true},
		{"ag/99999", true},
		{"aosp/88888", true},
		{"crrev.com/c/77777", true},
		{"crrev.com/i/66666", true},
		{"cl/472267", true},
		{"change-472267", true},
		{"1", true},
		{"123456789", true},
		{"0", false},
		{"012345678", false},
		{"1234567890", false},
		{"-1", false},
		{"+1", false},
		{"abc", false},
		{"472267/0", false},
		{"472267/01", false},
		{"472267/-1", false},
		{"472267/1234567890", false},
		{"472267/", false},
		{"/472267", false},
		{"my-feature", false},
		{"docs-builder-newpatchset", false},
		{"static-checks-pigweed", false},
		{"pigweed-linux-bazel", false},
		{"", false},
	}

	for _, tt := range tests {
		t.Run(tt.input, func(t *testing.T) {
			got := isChangeIdentifier(tt.input)
			if got != tt.want {
				t.Errorf("isChangeIdentifier(%q) = %v, want %v", tt.input, got, tt.want)
			}
		})
	}
}

func TestResolveActiveChangeID(t *testing.T) {
	ctx := context.Background()

	t.Run("HEAD has Change-Id on feature branch", func(t *testing.T) {
		cfg := &Config{
			Git: &MockGitRunner{
				RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
					if len(args) >= 2 && args[0] == "branch" && args[1] == "--show-current" {
						stdout.Write([]byte("my-feature\n"))
						return nil
					}
					if len(args) >= 3 && args[0] == "log" && args[1] == "-1" {
						stdout.Write([]byte("commit message\n\nChange-Id: Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e\n"))
						return nil
					}
					return nil
				},
			},
		}

		id, err := ResolveActiveChangeID(ctx, cfg)
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if id != "Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e" {
			t.Errorf("got %q, want Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e", id)
		}
	})

	t.Run("branch config has gerrit-change-id", func(t *testing.T) {
		cfg := &Config{
			Git: &MockGitRunner{
				RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
					if len(args) >= 2 && args[0] == "branch" && args[1] == "--show-current" {
						stdout.Write([]byte("my-feature\n"))
						return nil
					}
					if len(args) >= 3 && args[0] == "config" && args[2] == "branch.my-feature.gerrit-change-id" {
						stdout.Write([]byte("472267\n"))
						return nil
					}
					return fmt.Errorf("not handled")
				},
			},
		}

		id, err := ResolveActiveChangeID(ctx, cfg)
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if id != "472267" {
			t.Errorf("got %q, want 472267", id)
		}
	})

	t.Run("branch name encodes change number", func(t *testing.T) {
		for _, branchName := range []string{"cl/472267", "change-472267", "472267"} {
			cfg := &Config{
				Git: &MockGitRunner{
					RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
						if len(args) >= 2 && args[0] == "branch" && args[1] == "--show-current" {
							stdout.Write([]byte(branchName + "\n"))
							return nil
						}
						// No Change-Id in HEAD commit
						if len(args) >= 3 && args[0] == "log" && args[1] == "-1" {
							stdout.Write([]byte("WIP commit without footer\n"))
							return nil
						}
						return fmt.Errorf("not handled")
					},
				},
			}

			id, err := ResolveActiveChangeID(ctx, cfg)
			if err != nil {
				t.Fatalf("unexpected error for branch %s: %v", branchName, err)
			}
			if id != "472267" {
				t.Errorf("for branch %s got %q, want 472267", branchName, id)
			}
		}
	})

	t.Run("on main branch with 0 commits ahead", func(t *testing.T) {
		cfg := &Config{
			Git: &MockGitRunner{
				RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
					if len(args) >= 2 && args[0] == "branch" && args[1] == "--show-current" {
						stdout.Write([]byte("main\n"))
						return nil
					}
					if len(args) >= 2 && args[0] == "rev-list" && args[1] == "--count" {
						stdout.Write([]byte("0\n"))
						return nil
					}
					return nil
				},
			},
		}

		_, err := ResolveActiveChangeID(ctx, cfg)
		if err == nil {
			t.Fatal("expected error when on main with 0 commits ahead, got nil")
		}
		if !strings.Contains(err.Error(), "synced with origin") {
			t.Errorf("unexpected error message: %v", err)
		}
		if !strings.Contains(err.Error(), "gh pr list") {
			t.Errorf("expected error to suggest 'gh pr list', got: %v", err)
		}
		if !strings.Contains(err.Error(), "gh pr checkout") {
			t.Errorf("expected error to suggest 'gh pr checkout', got: %v", err)
		}
		if !strings.Contains(err.Error(), "gh pr create") {
			t.Errorf("expected error to suggest 'gh pr create', got: %v", err)
		}
	})

	t.Run("on main branch with 1 commit ahead", func(t *testing.T) {
		cfg := &Config{
			Git: &MockGitRunner{
				RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
					if len(args) >= 2 && args[0] == "branch" && args[1] == "--show-current" {
						stdout.Write([]byte("main\n"))
						return nil
					}
					if len(args) >= 2 && args[0] == "rev-list" && args[1] == "--count" {
						stdout.Write([]byte("1\n"))
						return nil
					}
					if len(args) >= 3 && args[0] == "log" && args[1] == "-1" {
						stdout.Write([]byte("local commit\n\nChange-Id: I1111222233334444555566667777888899990000\n"))
						return nil
					}
					return nil
				},
			},
		}

		id, err := ResolveActiveChangeID(ctx, cfg)
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if id != "I1111222233334444555566667777888899990000" {
			t.Errorf("got %q, want I1111222233334444555566667777888899990000", id)
		}
	})

	t.Run("feature branch with HEAD Change-Id does not resolve default branch", func(t *testing.T) {
		mock := &MockGitRunner{
			RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
				cmd := strings.Join(args, " ")
				switch cmd {
				case "branch --show-current":
					stdout.Write([]byte("my-feature\n"))
					return nil
				case "log -1 --format=%B":
					stdout.Write([]byte("feat: Fast path\n\nChange-Id: Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e\n"))
					return nil
				default:
					t.Fatalf("unexpected git subprocess on feature branch fast path: %s", cmd)
					return fmt.Errorf("unexpected: %s", cmd)
				}
			},
		}
		id, err := ResolveActiveChangeID(ctx, &Config{Git: mock})
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if id != "Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e" {
			t.Errorf("got %q, want Ic7c9a23e0aeef1af97a936896bfbf8a17cd5f96e", id)
		}
	})

	t.Run("on custom default branch with 0 commits ahead", func(t *testing.T) {
		repoDir := t.TempDir()
		if err := os.WriteFile(filepath.Join(repoDir, ".ghish.toml"), []byte("[gerrit]\ndefault_branch = \"develop\"\n"), 0o644); err != nil {
			t.Fatalf("WriteFile(.ghish.toml): %v", err)
		}
		cfg := &Config{
			CWD: repoDir,
			Git: (&MockGitRunner{}).
				WithBranch("develop").
				OnCommand("rev-list --count origin/develop..HEAD", "0\n"),
		}
		_, err := ResolveActiveChangeID(ctx, cfg)
		if err == nil || !strings.Contains(err.Error(), "synced with origin") {
			t.Fatalf("expected synced with origin error on custom default branch, got: %v", err)
		}
	})

	t.Run("nil config or git", func(t *testing.T) {
		_, err := ResolveActiveChangeID(ctx, nil)
		if err == nil {
			t.Fatal("expected error for nil config, got nil")
		}
	})
}

func TestResolveTargetChangeID(t *testing.T) {
	ctx := context.Background()

	t.Run("direct change number arg", func(t *testing.T) {
		cmd := &cobra.Command{}
		id, err := ResolveTargetChangeID(ctx, cmd, []string{"472267"})
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if id != "472267" {
			t.Errorf("got %q, want 472267", id)
		}
	})

	t.Run("Gerrit URL arg", func(t *testing.T) {
		cmd := &cobra.Command{}
		rawURL := "https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/472267/3"
		id, err := ResolveTargetChangeID(ctx, cmd, []string{rawURL})
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if id != rawURL {
			t.Errorf("got %q, want %q", id, rawURL)
		}
	})

	t.Run("branch name with git config", func(t *testing.T) {
		cmd := mockCmdWithGit(ctx, &MockGitRunner{
			RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
				if len(args) >= 3 && args[0] == "config" && args[2] == "branch.my-feature.gerrit-change-id" {
					stdout.Write([]byte("472267\n"))
					return nil
				}
				return fmt.Errorf("not handled")
			},
		})

		id, err := ResolveTargetChangeID(ctx, cmd, []string{"my-feature"})
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if id != "472267" {
			t.Errorf("got %q, want 472267", id)
		}
	})

	t.Run("local branch with Change-Id in commit", func(t *testing.T) {
		cmd := mockCmdWithGit(ctx, &MockGitRunner{
			RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
				if len(args) >= 3 && args[0] == "rev-parse" && args[2] == "refs/heads/feature-x" {
					return nil
				}
				if len(args) >= 4 && args[0] == "log" && args[3] == "refs/heads/feature-x" {
					stdout.Write([]byte("Commit on feature-x\n\nChange-Id: I2222333344445555666677778888999900001111\n"))
					return nil
				}
				return fmt.Errorf("not handled")
			},
		})

		id, err := ResolveTargetChangeID(ctx, cmd, []string{"feature-x"})
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if id != "I2222333344445555666677778888999900001111" {
			t.Errorf("got %q, want I2222333344445555666677778888999900001111", id)
		}
	})

	t.Run("local branch without Change-Id returns error", func(t *testing.T) {
		cmd := mockCmdWithGit(ctx, &MockGitRunner{
			RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
				if len(args) >= 3 && args[0] == "rev-parse" && args[2] == "refs/heads/no-id-branch" {
					return nil
				}
				if len(args) >= 4 && args[0] == "log" {
					stdout.Write([]byte("Commit without change-id\n"))
					return nil
				}
				return fmt.Errorf("not handled")
			},
		})

		_, err := ResolveTargetChangeID(ctx, cmd, []string{"no-id-branch"})
		if err == nil {
			t.Fatal("expected error when branch has no Change-Id, got nil")
		}
		if !strings.Contains(err.Error(), "has no associated Gerrit Change-Id") {
			t.Errorf("unexpected error: %v", err)
		}
	})

	t.Run("no args defaults to active change", func(t *testing.T) {
		cmd := mockCmdWithGit(ctx, &MockGitRunner{
			RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
				if len(args) >= 2 && args[0] == "branch" && args[1] == "--show-current" {
					stdout.Write([]byte("active-branch\n"))
					return nil
				}
				if len(args) >= 3 && args[0] == "log" && args[1] == "-1" {
					stdout.Write([]byte("local commit\n\nChange-Id: I9999888877776666555544443333222211110000\n"))
					return nil
				}
				return fmt.Errorf("not handled")
			},
		})

		id, err := ResolveTargetChangeID(ctx, cmd, nil)
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if id != "I9999888877776666555544443333222211110000" {
			t.Errorf("got %q, want I9999888877776666555544443333222211110000", id)
		}
	})

	t.Run("dash-prefixed target is returned without invoking git", func(t *testing.T) {
		mock := &MockGitRunner{}
		mock.OnError("config --get branch.--upload-pack=x", fmt.Errorf("unexpected git call"))
		mock.OnError("rev-parse --verify refs/heads/--upload-pack=x", fmt.Errorf("unexpected git call"))
		mock.OnError("rev-parse --verify --upload-pack=x", fmt.Errorf("unexpected git call"))
		cmd := mockCmdWithGit(ctx, mock)

		id, err := ResolveTargetChangeID(ctx, cmd, []string{"--upload-pack=x"})
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if id != "--upload-pack=x" {
			t.Errorf("got %q, want %q", id, "--upload-pack=x")
		}
		if mock.HasCall("--upload-pack") {
			t.Errorf("expected no git call with --upload-pack, got calls: %v", mock.Calls)
		}
	})

	t.Run("commit-ish with Change-Id", func(t *testing.T) {
		const (
			baseSHA    = "1170aeea20000000000000000000000000000001"
			fullNumSHA = "1234567890120000000000000000000000000000"
			baseID     = "Icb4065c8a7a932f8d8b42d0190cb9280b8b7ee32"
		)
		tests := []struct {
			name string
			ref  string
			sha  string
		}{
			{name: "1170aeea2", ref: "1170aeea2", sha: baseSHA},
			{name: "HEAD~1", ref: "HEAD~1", sha: baseSHA},
			{name: "origin/main", ref: "origin/main", sha: baseSHA},
			{name: "12-digit numeric SHA is not a change number", ref: "123456789012", sha: fullNumSHA},
		}
		for _, tc := range tests {
			t.Run(tc.name, func(t *testing.T) {
				mock := (&MockGitRunner{
					RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
						return fmt.Errorf("not handled: %s", strings.Join(args, " "))
					},
				}).
					OnCommand("rev-parse --verify "+tc.ref+"^{commit}", tc.sha+"\n").
					OnCommand("log -1 --format=%B "+tc.sha, "pw_foo: Base commit\n\nChange-Id: "+baseID+"\n")
				cmd := mockCmdWithGit(ctx, mock)

				id, err := ResolveTargetChangeID(ctx, cmd, []string{tc.ref})
				if err != nil {
					t.Fatalf("unexpected error: %v", err)
				}
				if id != baseID {
					t.Errorf("got %q, want %q", id, baseID)
				}
			})
		}
	})

	t.Run("unresolvable target falls through unchanged", func(t *testing.T) {
		mock := &MockGitRunner{
			RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
				return fmt.Errorf("not handled: %s", strings.Join(args, " "))
			},
		}
		cmd := mockCmdWithGit(ctx, mock)

		id, err := ResolveTargetChangeID(ctx, cmd, []string{"unknown-ref"})
		if err != nil {
			t.Fatalf("unexpected error: %v", err)
		}
		if id != "unknown-ref" {
			t.Errorf("got %q, want %q", id, "unknown-ref")
		}
		if !mock.HasCall("rev-parse --verify unknown-ref^{commit}") {
			t.Errorf("expected rev-parse probe for unknown-ref, got calls: %v", mock.Calls)
		}
	})

	t.Run("commit-ish CommitMessage failure returns error", func(t *testing.T) {
		const baseSHA = "1170aeea20000000000000000000000000000001"
		mock := (&MockGitRunner{
			RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
				return fmt.Errorf("not handled: %s", strings.Join(args, " "))
			},
		}).
			OnCommand("rev-parse --verify 1170aeea2^{commit}", baseSHA+"\n").
			OnError("log -1 --format=%B "+baseSHA, fmt.Errorf("corrupt commit object"))
		cmd := mockCmdWithGit(ctx, mock)

		_, err := ResolveTargetChangeID(ctx, cmd, []string{"1170aeea2"})
		if err == nil {
			t.Fatal("expected error when CommitMessage fails, got nil")
		}
		for _, want := range []string{"reading commit message for " + baseSHA, "corrupt commit object"} {
			if !strings.Contains(err.Error(), want) {
				t.Errorf("expected error to contain %q, got: %v", want, err)
			}
		}
	})

	t.Run("local commit without Change-Id returns error", func(t *testing.T) {
		const baseSHA = "1170aeea20000000000000000000000000000001"
		mock := (&MockGitRunner{
			RunFn: func(ctx context.Context, stdout, stderr io.Writer, args ...string) error {
				return fmt.Errorf("not handled: %s", strings.Join(args, " "))
			},
		}).
			OnCommand("rev-parse --verify HEAD~1^{commit}", baseSHA+"\n").
			OnCommand("log -1 --format=%B "+baseSHA, "pw_foo: Commit without change-id\n")
		cmd := mockCmdWithGit(ctx, mock)

		_, err := ResolveTargetChangeID(ctx, cmd, []string{"HEAD~1"})
		if err == nil {
			t.Fatal("expected error when commit has no Change-Id, got nil")
		}
		for _, want := range []string{
			"has no Gerrit Change-Id trailer",
			baseSHA,
			"./gh hook install --git",
			"reword",
			"git rebase -i " + baseSHA + "~1",
		} {
			if !strings.Contains(err.Error(), want) {
				t.Errorf("expected error to contain %q, got: %v", want, err)
			}
		}
	})
}

func TestExtractTrailers(t *testing.T) {
	const cid = "Change-Id: I1234567890abcdef1234567890abcdef12345678"

	tests := []struct {
		name string
		msg  string
		want []string
	}{
		{
			name: "canonical trailer block, bug value normalized",
			msg: "pw_foo: Fix issue\n\nLong explanation.\n\n" +
				"Bug: https://issues.pigweed.dev/issues/123456\nTest: bazelisk test //...\n" + cid + "\n",
			want: []string{
				"Bug: b/123456",
				"Test: bazelisk test //...",
				cid,
			},
		},
		{
			// The trailer block is not always last. A message ending in a
			// prose paragraph whose first word is capitalized-word-colon used
			// to hide the real trailer block entirely, destroying Change-Id.
			name: "trailing prose paragraph does not hide the real trailer block",
			msg: "pw_foo: Add bar\n\nSome body text.\n\nBug: b/12345\n" + cid + "\n\n" +
				"Note: reviewers please look at the retry logic.\n",
			want: []string{
				"Bug: b/12345",
				cid,
				"Note: reviewers please look at the retry logic.",
			},
		},
		{
			// Gerrit and `git cherry-pick -x` append this line inside the
			// trailer block. It used to disqualify the whole block and send
			// extraction down an allowlist that silently deleted everything
			// except Change-Id/Bug/Fixed/Reviewed-*/Tested-*/Signed-off-*.
			name: "cherry-pick footer does not disqualify the trailer block",
			msg: "pw_foo: Add bar\n\nBody.\n\nBug: b/12345\n" +
				"Co-authored-by: Alice <alice@example.com>\n" +
				"Cq-Include-Trybots: luci.pigweed.try:foo\n" + cid + "\n" +
				"(cherry picked from commit deadbeefdeadbeefdeadbeefdeadbeefdeadbeef)\n",
			want: []string{
				"Bug: b/12345",
				"Co-authored-by: Alice <alice@example.com>",
				"Cq-Include-Trybots: luci.pigweed.try:foo",
				cid,
				"(cherry picked from commit deadbeefdeadbeefdeadbeefdeadbeefdeadbeef)",
			},
		},
		{
			// The counterweight to the case above: a paragraph of ordinary
			// prose must not be promoted into trailers just because one of
			// its lines happens to contain a colon.
			name: "prose paragraph containing a colon line is not a trailer block",
			msg: "pw_foo: Add bar\n\n" +
				"Note: this paragraph explains something\nand continues on this line.\n\n" +
				"Bug: b/12345\n" + cid + "\n",
			want: []string{"Bug: b/12345", cid},
		},
		{
			name: "free-text bug value is preserved verbatim",
			msg:  "pw_foo: Add bar\n\nBody.\n\nBug: none, see the design doc\n" + cid + "\n",
			want: []string{"Bug: none, see the design doc", cid},
		},
		{
			name: "multi-line trailer continuation is kept with its trailer",
			msg:  "pw_foo: Add bar\n\nBody.\n\nBug: b/1\nTest: ran locally\n  with extra detail\n" + cid + "\n",
			want: []string{
				"Bug: b/1",
				"Test: ran locally\n  with extra detail",
				cid,
			},
		},
		{
			name: "duplicate keys are all preserved",
			msg:  "pw_foo: Add bar\n\nBody.\n\nBug: b/1\nBug: b/2\n" + cid + "\n",
			want: []string{"Bug: b/1", "Bug: b/2", cid},
		},
		{
			name: "CRLF line endings",
			msg:  "pw_foo: Add bar\r\n\r\nBody.\r\n\r\nBug: b/12345\r\n" + cid + "\r\n",
			want: []string{"Bug: b/12345", cid},
		},
		{
			name: "subject only has no trailers",
			msg:  "pw_foo: Add bar\n",
			want: nil,
		},
		{
			// A subject line is never a trailer, even though "pw_foo: Add bar"
			// matches the trailer shape exactly.
			name: "subject that looks like a trailer is not extracted",
			msg:  "pw_foo: Add bar\n\nJust a body with no trailers.\n",
			want: nil,
		},
		{
			name: "empty message",
			msg:  "",
			want: nil,
		},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			got := ExtractTrailers(tt.msg)
			if !reflect.DeepEqual(got, tt.want) {
				t.Errorf("ExtractTrailers()\n got: %#v\nwant: %#v", got, tt.want)
			}
		})
	}
}

// TestExtractTrailers_NeverLosesATrailerKey is the invariant that matters more
// than any individual case: whatever shape the message takes, a key that was
// in the original must still be there afterwards. Losing Change-Id means the
// next push creates a duplicate CL instead of a new patchset.
func TestExtractTrailers_NeverLosesATrailerKey(t *testing.T) {
	const cid = "Change-Id: I1234567890abcdef1234567890abcdef12345678"

	messages := []string{
		"s: t\n\nBody.\n\nBug: b/1\n" + cid + "\n",
		"s: t\n\nBody.\n\nBug: b/1\n" + cid + "\n\nNote: trailing prose.\n",
		"s: t\n\nBody.\n\nBug: b/1\nCo-authored-by: A <a@e.com>\n" + cid + "\n(cherry picked from commit abc)\n",
		"s: t\n\nBug: b/1\n" + cid + "\n",
		"s: t\n\nBody.\n\nFixed: b/2\nCq-Depend: chromium:123\n" + cid + "\n",
		"s: t\r\n\r\nBody.\r\n\r\nBug: b/1\r\n" + cid + "\r\n",
	}

	// Keys that carry meaning Gerrit or Buganizer acts on. Losing any of these
	// silently changes what the change does.
	criticalKeys := []string{"Change-Id", "Bug", "Fixed", "Co-authored-by", "Cq-Depend"}

	for _, msg := range messages {
		t.Run(strings.SplitN(msg, "\n", 2)[0]+"...", func(t *testing.T) {
			got := strings.Join(ExtractTrailers(msg), "\n")
			for _, key := range criticalKeys {
				if !strings.Contains(msg, key+":") {
					continue
				}
				if !strings.Contains(got, key+":") {
					t.Errorf("trailer key %q present in the original message was dropped.\nMessage:\n%s\nExtracted:\n%s",
						key, msg, got)
				}
			}
		})
	}
}

func TestMergeTrailers(t *testing.T) {
	origTrailers := []string{
		"Bug: https://issues.pigweed.dev/issues/123456",
		"Change-Id: I1234567890abcdef1234567890abcdef12345678",
	}

	t.Run("appends missing trailers to empty body", func(t *testing.T) {
		got := MergeTrailers("", origTrailers)
		want := "Bug: b/123456\nChange-Id: I1234567890abcdef1234567890abcdef12345678\n"
		if got != want {
			t.Errorf("MergeTrailers got %q, want %q", got, want)
		}
	})

	t.Run("preserves existing body and normalizes bug in new body", func(t *testing.T) {
		body := "New body description.\n\nBug: 987654"
		got := MergeTrailers(body, origTrailers)
		// Since Bug is already in body, it should keep the new bug (normalized) and append Change-Id
		if !strings.Contains(got, "Bug: b/987654") {
			t.Errorf("expected Bug: b/987654 in merged body, got: %q", got)
		}
		if !strings.Contains(got, "Change-Id: I1234567890abcdef1234567890abcdef12345678") {
			t.Errorf("expected Change-Id preserved, got: %q", got)
		}
	})

	t.Run("does not reindent an indented code sample in the body", func(t *testing.T) {
		// Pigweed's style guide indents code samples by two spaces, and an
		// indented `key: value` line is content, not a trailer. Stripping that
		// indentation silently rewrites the user's body.
		body := "Explain the thing.\n\nExample config:\n\n  key: value\n  other: thing\n"
		got := MergeTrailers(body, origTrailers)

		for _, want := range []string{"  key: value", "  other: thing"} {
			if !strings.Contains(got, want) {
				t.Errorf("indentation of %q was not preserved, got:\n%s", want, got)
			}
		}
	})

	t.Run("keeps a keyless footer line such as the cherry-pick provenance", func(t *testing.T) {
		const provenance = "(cherry picked from commit deadbeef)"
		got := MergeTrailers("New body.", []string{
			"Change-Id: I1234567890abcdef1234567890abcdef12345678",
			provenance,
		})
		if !strings.Contains(got, provenance) {
			t.Errorf("cherry-pick provenance line was dropped, got:\n%s", got)
		}
	})

	t.Run("does not duplicate a footer line already present in the body", func(t *testing.T) {
		const provenance = "(cherry picked from commit deadbeef)"
		got := MergeTrailers("New body.\n\n"+provenance, []string{provenance})
		if n := strings.Count(got, provenance); n != 1 {
			t.Errorf("expected the footer line exactly once, got %d:\n%s", n, got)
		}
	})

	t.Run("appends missing trailers to whitespace-only body", func(t *testing.T) {
		got := MergeTrailers("   \n", origTrailers)
		want := "Bug: b/123456\nChange-Id: I1234567890abcdef1234567890abcdef12345678\n"
		if got != want {
			t.Errorf("MergeTrailers got %q, want %q", got, want)
		}
	})

	t.Run("preserves prose wrapping onto Bug or Change-Id without dropping trailers", func(t *testing.T) {
		body := "Explain why commit messages keep\nBug: 12345 and\nChange-Id: footers intact."
		got := MergeTrailers(body, origTrailers)
		want := body + "\n\nBug: b/123456\nChange-Id: I1234567890abcdef1234567890abcdef12345678\n"
		if got != want {
			t.Errorf("MergeTrailers\n got: %q\nwant: %q", got, want)
		}
	})

	t.Run("preserves real Change-Id when body has example Change-Id followed by prose", func(t *testing.T) {
		got := MergeTrailers("Change-Id: I12345\n\nShort IDs are rejected.", origTrailers)
		want := "Change-Id: I12345\n\nShort IDs are rejected.\n\nBug: b/123456\nChange-Id: I1234567890abcdef1234567890abcdef12345678\n"
		if got != want {
			t.Errorf("MergeTrailers\n got: %q\nwant: %q", got, want)
		}
	})
}

func TestUpsertTrailer(t *testing.T) {
	const cid = "Change-Id: I1234567890abcdef1234567890abcdef12345678"

	tests := []struct {
		name    string
		msg     string
		trailer string
		want    string
	}{
		{
			name:    "replaces an existing trailer in place",
			msg:     "s: t\n\nBody.\n\nBug: b/1\n" + cid + "\n",
			trailer: "Bug: b/2",
			want:    "s: t\n\nBody.\n\nBug: b/2\n" + cid + "\n",
		},
		{
			name:    "inserts bug trailer above Change-Id when the key is absent",
			msg:     "s: t\n\nBody.\n\n" + cid + "\n",
			trailer: "Bug: b/2",
			want:    "s: t\n\nBody.\n\nBug: b/2\n" + cid + "\n",
		},
		{
			name:    "appends non-bug trailer to the existing trailer block when the key is absent",
			msg:     "s: t\n\nBody.\n\n" + cid + "\n",
			trailer: "Reviewed-by: A <a@e.com>",
			want:    "s: t\n\nBody.\n\n" + cid + "\nReviewed-by: A <a@e.com>\n",
		},
		{
			name:    "starts a trailer block when the message has none",
			msg:     "s: t\n\nJust prose, no trailers.\n",
			trailer: "Bug: b/2",
			want:    "s: t\n\nJust prose, no trailers.\n\nBug: b/2\n",
		},
		{
			name:    "starts a trailer block on a subject-only message",
			msg:     "s: t\n",
			trailer: "Bug: b/2",
			want:    "s: t\n\nBug: b/2\n",
		},
		{
			// Two Bug: lines and one --bug flag is unambiguous: the flag says
			// what the bug is now. Leaving a stale duplicate behind would link
			// a bug the user just replaced.
			name:    "collapses duplicate keys to a single trailer",
			msg:     "s: t\n\nBody.\n\nBug: b/1\nBug: b/2\n" + cid + "\n",
			trailer: "Bug: b/3",
			want:    "s: t\n\nBody.\n\nBug: b/3\n" + cid + "\n",
		},
		{
			name:    "matches the key case-insensitively",
			msg:     "s: t\n\nBody.\n\nbug: b/1\n" + cid + "\n",
			trailer: "Bug: b/2",
			want:    "s: t\n\nBody.\n\nBug: b/2\n" + cid + "\n",
		},
		{
			// The continuation belongs to the trailer being replaced, so it
			// must go with it. Leaving it behind would strand a fragment of
			// the old value under the new one.
			name:    "drops the continuation lines of the replaced trailer",
			msg:     "s: t\n\nBody.\n\nBug: b/1\n  and more detail\n" + cid + "\n",
			trailer: "Bug: b/2",
			want:    "s: t\n\nBody.\n\nBug: b/2\n" + cid + "\n",
		},
		{
			// A prose paragraph is not a trailer block, so a line inside it
			// that happens to start with the key is body text. Rewriting it
			// would silently edit the author's prose.
			name:    "leaves a lookalike line in a prose paragraph alone",
			msg:     "s: t\n\nBug: this paragraph is prose\nbecause it has a second line.\n\n" + cid + "\n",
			trailer: "Bug: b/2",
			want:    "s: t\n\nBug: this paragraph is prose\nbecause it has a second line.\n\nBug: b/2\n" + cid + "\n",
		},
		{
			name:    "other trailers are untouched",
			msg:     "s: t\n\nBody.\n\nCo-authored-by: A <a@e.com>\nBug: b/1\nTest: none\n",
			trailer: "Bug: b/2",
			want:    "s: t\n\nBody.\n\nCo-authored-by: A <a@e.com>\nBug: b/2\nTest: none\n",
		},
		{
			name:    "CRLF input is normalized",
			msg:     "s: t\r\n\r\nBody.\r\n\r\nBug: b/1\r\n",
			trailer: "Bug: b/2",
			want:    "s: t\n\nBody.\n\nBug: b/2\n",
		},
	}

	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			got, err := UpsertTrailer(tt.msg, tt.trailer)
			if err != nil {
				t.Fatalf("UpsertTrailer returned an error: %v", err)
			}
			if got != tt.want {
				t.Errorf("UpsertTrailer()\n got: %q\nwant: %q", got, tt.want)
			}
		})
	}
}

// TestUpsertTrailer_RejectsMalformedTrailer covers the invariant violation.
// A caller that passes something which is not a `Key: value` line has a bug,
// and returning the message unchanged would hide it.
func TestUpsertTrailer_RejectsMalformedTrailer(t *testing.T) {
	if _, err := UpsertTrailer("s: t\n", "not a trailer"); err == nil {
		t.Error("Expected an error for a malformed trailer line, got nil")
	}
}

// TestUpsertTrailer_PreservesOtherTrailers is the counterpart to the
// ExtractTrailers invariant: setting one trailer must never cost another.
func TestUpsertTrailer_PreservesOtherTrailers(t *testing.T) {
	const provenance = "(cherry picked from commit deadbeef)"
	msg := "s: t\n\nBody.\n\nBug: b/1\nCo-authored-by: A <a@e.com>\n" +
		"Cq-Include-Trybots: luci.pigweed.try:foo\n" +
		"Change-Id: I1234567890abcdef1234567890abcdef12345678\n" + provenance + "\n"

	got, err := UpsertTrailer(msg, "Fixed: b/99")
	if err != nil {
		t.Fatalf("UpsertTrailer returned an error: %v", err)
	}
	for _, want := range []string{
		"Bug: b/1",
		"Co-authored-by: A <a@e.com>",
		"Cq-Include-Trybots: luci.pigweed.try:foo",
		"Change-Id: I1234567890abcdef1234567890abcdef12345678",
		provenance,
		"Fixed: b/99",
	} {
		if !strings.Contains(got, want) {
			t.Errorf("DATA LOSS: %q missing after upsert:\n%s", want, got)
		}
	}
}

func TestNormalizeCQArgs(t *testing.T) {
	tests := []struct {
		name string
		in   []string
		want []string
	}{
		{
			name: "rewrites --cq 1 to --cq=1",
			in:   []string{"pr", "push", "--cq", "1"},
			want: []string{"pr", "push", "--cq=1"},
		},
		{
			name: "rewrites --cq 2 to --cq=2",
			in:   []string{"pr", "push", "--cq", "2"},
			want: []string{"pr", "push", "--cq=2"},
		},
		{
			name: "rewrites --cq 0 to --cq=0",
			in:   []string{"pr", "edit", "--cq", "0"},
			want: []string{"pr", "edit", "--cq=0"},
		},
		{
			// -q was unbound because it is gh's --jq. Leaving it alone means
			// cobra reports an unknown shorthand instead of a confusing
			// "invalid argument" against a rewritten -q=1.
			name: "leaves -q alone now that the shorthand is unbound",
			in:   []string{"pr", "push", "-q", "1"},
			want: []string{"pr", "push", "-q", "1"},
		},
		{
			name: "leaves standalone --cq untouched",
			in:   []string{"pr", "push", "--cq"},
			want: []string{"pr", "push", "--cq"},
		},
		{
			name: "leaves --cq followed by another flag untouched",
			in:   []string{"pr", "push", "--cq", "--reviewer", "a@b.com"},
			want: []string{"pr", "push", "--cq", "--reviewer", "a@b.com"},
		},
		{
			name: "leaves --cq followed by non-number untouched",
			in:   []string{"pr", "push", "--cq", "my-branch"},
			want: []string{"pr", "push", "--cq", "my-branch"},
		},
		{
			name: "leaves --cq=1 untouched",
			in:   []string{"pr", "push", "--cq=1"},
			want: []string{"pr", "push", "--cq=1"},
		},
		{
			name: "rewrites --trigger 1 to --trigger=1",
			in:   []string{"pr", "push", "--trigger", "1"},
			want: []string{"pr", "push", "--trigger=1"},
		},
		{
			name: "rewrites --trigger 2 to --trigger=2",
			in:   []string{"pr", "edit", "--trigger", "2"},
			want: []string{"pr", "edit", "--trigger=2"},
		},
		{
			name: "leaves standalone --trigger untouched",
			in:   []string{"pr", "push", "--trigger"},
			want: []string{"pr", "push", "--trigger"},
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			got := NormalizeCQArgs(tc.in)
			if !reflect.DeepEqual(got, tc.want) {
				t.Errorf("NormalizeCQArgs(%v) = %v, want %v", tc.in, got, tc.want)
			}
		})
	}
}

func TestFindChangeIDInCommitRange(t *testing.T) {
	ctx := context.Background()

	t.Run("finds first Change-Id in multi-commit range", func(t *testing.T) {
		mockGit := NewMockGit(t).
			OnCommand("log -10 --format=%B origin/main..HEAD", "Fix doc typo\n\nChange-Id: I1111111111111111111111111111111111111111\n\nEarlier commit\n\nChange-Id: I2222222222222222222222222222222222222222")
		got := findChangeIDInCommitRange(ctx, NewGitClient(mockGit), "origin/main..HEAD")
		if got != "I1111111111111111111111111111111111111111" {
			t.Errorf("got %q, want I1111111111111111111111111111111111111111", got)
		}
	})

	t.Run("returns empty when no Change-Id in range", func(t *testing.T) {
		mockGit := NewMockGit(t).
			OnCommand("log -10 --format=%B origin/main..refs/heads/feat", "Regular commit without change id\n\nAnother commit")
		got := findChangeIDInCommitRange(ctx, NewGitClient(mockGit), "origin/main..refs/heads/feat")
		if got != "" {
			t.Errorf("got %q, want empty string", got)
		}
	})

	t.Run("returns empty when git log fails", func(t *testing.T) {
		mockGit := NewMockGit(t).
			OnError("log -10 --format=%B origin/main..HEAD", fmt.Errorf("git error"))
		got := findChangeIDInCommitRange(ctx, NewGitClient(mockGit), "origin/main..HEAD")
		if got != "" {
			t.Errorf("got %q, want empty string", got)
		}
	})
}

func TestValidateChangeIDFooters(t *testing.T) {
	for _, valid := range []string{
		"pw_foo: Clean subject\n\nChange-Id: I1111111111111111111111111111111111111111\n",
		"pw_foo: Indented example\n\n  Change-Id: I12345\n\nChange-Id: I1111111111111111111111111111111111111111\n",
		"pw_foo: Prose after example\n\nChange-Id: I12345\n\nShort IDs are rejected.\n\nChange-Id: I1111111111111111111111111111111111111111\n",
		"pw_foo: URL and colon token\n\nhttps://example.com/path\n\nfoo:bar\n",
	} {
		if err := ValidateChangeIDFooters(valid, ""); err != nil {
			t.Fatalf("expected commit message %q to pass, got: %v", valid, err)
		}
	}

	if got := ExtractTrailers("pw_foo: URL and colon token\n\nhttps://example.com/path\n\nfoo:bar\n"); got != nil {
		t.Fatalf("expected URLs and colon tokens without space not to match as trailers, got: %#v", got)
	}

	gotSibling := ExtractTrailers("pw_foo: Sibling\n\nBug: 123\nChange-Id:\n")
	wantSibling := []string{"Bug: b/123", "Change-Id:"}
	if !reflect.DeepEqual(gotSibling, wantSibling) {
		t.Fatalf("ExtractTrailers() = %#v, want %#v", gotSibling, wantSibling)
	}

	for _, bad := range []string{
		"pw_foo: Hand-rolled Change-Id\n\nChange-Id: I12345\n",
		"pw_foo: Missing leading I\n\nChange-Id: 1111111111111111111111111111111111111111\n",
		"pw_foo: Bare Change-Id\n\nChange-Id:\n",
		"pw_foo: Trailing-space Change-Id\n\nChange-Id: \n",
		"pw_foo: Sibling bug + bare Change-Id\n\nBug: b/123\nChange-Id:\n",
	} {
		err := ValidateChangeIDFooters(bad, "")
		if err == nil || !strings.Contains(err.Error(), "malformed Gerrit Change-Id trailer") || !strings.Contains(err.Error(), "./gh pr push") {
			t.Fatalf("expected malformed Change-Id error with push hint for %q, got: %v", bad, err)
		}
	}

	for _, source := range []string{"--body", "--body-file"} {
		err := ValidateChangeIDFooters("subject\n\nChange-Id: I12345\n", source)
		wantPrefix := fmt.Sprintf(`malformed Gerrit Change-Id trailer "Change-Id: I12345" in %s: expected "I" followed by 40 hex digits`, source)
		if err == nil || !strings.Contains(err.Error(), wantPrefix) {
			t.Fatalf("expected %q in error for %s, got: %v", wantPrefix, source, err)
		}
		if strings.Contains(err.Error(), "./gh pr push") {
			t.Fatalf("expected no ./gh pr push hint for %s, got: %v", source, err)
		}
	}
}
