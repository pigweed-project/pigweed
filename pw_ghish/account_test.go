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
	"errors"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"reflect"
	"slices"
	"testing"
	"time"

	"github.com/spf13/cobra"
)

func TestFormatAccount(t *testing.T) {
	tests := []struct {
		name     string
		acc      AccountInfo
		expected string
	}{
		{
			name: "username takes highest priority",
			acc: AccountInfo{
				AccountID: 100,
				Username:  "jdoe",
				Name:      "John Doe",
				Email:     "jdoe@example.com",
			},
			expected: "jdoe",
		},
		{
			name: "name takes priority when username is empty",
			acc: AccountInfo{
				AccountID: 101,
				Name:      "Jane Smith",
				Email:     "jsmith@example.com",
			},
			expected: "Jane Smith",
		},
		{
			name: "email used when username and name are empty",
			acc: AccountInfo{
				AccountID: 102,
				Email:     "bot@example.com",
			},
			expected: "bot@example.com",
		},
		{
			name: "account ID used when string fields are empty",
			acc: AccountInfo{
				AccountID: 103,
			},
			expected: "account #103",
		},
		{
			name:     "empty account info returns empty string",
			acc:      AccountInfo{},
			expected: "",
		},
		{
			name: "whitespace is trimmed",
			acc: AccountInfo{
				Username: "  trimmed_user  ",
				Name:     "  Trimmed Name  ",
			},
			expected: "trimmed_user",
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			got := FormatAccount(tc.acc)
			if got != tc.expected {
				t.Errorf("FormatAccount() = %q, want %q", got, tc.expected)
			}
		})
	}
}

func TestBuildAttentionMap(t *testing.T) {
	t.Run("nil or empty map", func(t *testing.T) {
		m := BuildAttentionMap(nil)
		if m == nil {
			t.Fatal("expected non-nil map")
		}
		if len(m) != 0 {
			t.Errorf("expected empty map, got %v", m)
		}
		if m[123] {
			t.Error("expected false for arbitrary lookup")
		}
	})

	t.Run("populates valid account IDs and ignores 0", func(t *testing.T) {
		attnSet := map[string]AttentionSetInfo{
			"10": {Account: AccountInfo{AccountID: 10}},
			"20": {Account: AccountInfo{AccountID: 20}},
			"0":  {Account: AccountInfo{AccountID: 0}},
		}
		m := BuildAttentionMap(attnSet)
		if !m[10] {
			t.Errorf("expected account 10 in attention set")
		}
		if !m[20] {
			t.Errorf("expected account 20 in attention set")
		}
		if m[0] {
			t.Errorf("did not expect account 0 in attention set")
		}
		if m[30] {
			t.Errorf("did not expect account 30 in attention set")
		}
	})
}

func TestFormatReviewer(t *testing.T) {
	acc := AccountInfo{Name: "Alice"}

	tests := []struct {
		name        string
		inAttention bool
		isCC        bool
		expected    string
	}{
		{
			name:        "regular reviewer not in attention",
			inAttention: false,
			isCC:        false,
			expected:    "Alice",
		},
		{
			name:        "regular reviewer in attention",
			inAttention: true,
			isCC:        false,
			expected:    "Alice (attention)",
		},
		{
			name:        "cc not in attention",
			inAttention: false,
			isCC:        true,
			expected:    "Alice (cc)",
		},
		{
			name:        "cc in attention",
			inAttention: true,
			isCC:        true,
			expected:    "Alice (cc, attention)",
		},
	}

	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			got := FormatReviewer(acc, tc.inAttention, tc.isCC)
			if got != tc.expected {
				t.Errorf("FormatReviewer() = %q, want %q", got, tc.expected)
			}
		})
	}
}

func TestFormatChangeReviewersAndAssignees(t *testing.T) {
	t.Run("nil change returns nil", func(t *testing.T) {
		assignees, reviewers := FormatChangeReviewersAndAssignees(nil)
		if assignees != nil || reviewers != nil {
			t.Errorf("expected nil slices for nil change, got %v, %v", assignees, reviewers)
		}
	})

	t.Run("comprehensive change formatting", func(t *testing.T) {
		change := &ChangeInfo{
			Owner: AccountInfo{
				AccountID: 1,
				Name:      "Owner Alice",
			},
			Reviewers: map[string][]AccountInfo{
				"REVIEWER": {
					{AccountID: 2, Name: "Bob"},
					{AccountID: 3, Name: "Charlie"},
				},
				"CC": {
					{AccountID: 4, Name: "Dave"},
					{AccountID: 5, Name: "Eve"},
				},
			},
			AttentionSet: map[string]AttentionSetInfo{
				"1": {Account: AccountInfo{AccountID: 1, Name: "Owner Alice"}},
				"2": {Account: AccountInfo{AccountID: 2, Name: "Bob"}},
				"5": {Account: AccountInfo{AccountID: 5, Name: "Eve"}},
				"9": {Account: AccountInfo{AccountID: 9, Name: "Frank"}}, // remaining attention set
			},
		}

		assignees, reviewers := FormatChangeReviewersAndAssignees(change)

		wantAssignees := []string{
			"Owner Alice (attention)",
			"Dave (cc)",
			"Eve (cc, attention)",
			"Frank (attention)",
		}
		wantReviewers := []string{
			"Bob (attention)",
			"Charlie",
		}

		if !reflect.DeepEqual(assignees, wantAssignees) {
			t.Errorf("assignees mismatch\ngot:  %v\nwant: %v", assignees, wantAssignees)
		}
		if !reflect.DeepEqual(reviewers, wantReviewers) {
			t.Errorf("reviewers mismatch\ngot:  %v\nwant: %v", reviewers, wantReviewers)
		}
	})

	t.Run("ignores service account bot reviewers while preserving humans", func(t *testing.T) {
		change := &ChangeInfo{
			Owner: AccountInfo{
				AccountID: 1,
				Name:      "Owner Alice",
			},
			Reviewers: map[string][]AccountInfo{
				"REVIEWER": {
					{
						AccountID:   1002720,
						Name:        "android-build-ayeaye@system.gserviceaccount.com",
						DisplayName: "Lint",
						Email:       "android-build-ayeaye@system.gserviceaccount.com",
						Tags:        []string{"SERVICE_USER"},
					},
					{
						AccountID: 2,
						Name:      "Human Bob",
						Email:     "bob@example.com",
					},
					{
						AccountID: 1002722,
						Name:      "CQ Bot Account",
						Email:     "cq-bot@example.org",
						Tags:      []string{"SERVICE_USER"},
					},
				},
				"CC": {
					{
						AccountID: 1002721,
						Name:      "pigweed-try-builder",
						Email:     "pigweed-try-builder@pigweed-service-accounts.iam.gserviceaccount.com",
					},
					{
						AccountID: 3,
						Name:      "Human Carol",
						Email:     "carol@example.com",
					},
				},
			},
			AttentionSet: map[string]AttentionSetInfo{
				// Minimal AttentionSet entries without Email/Tags so seenAccs[acc.AccountID]
				// deduplication from skipped REVIEWER/CC bots is directly exercised.
				"1002720": {
					Account: AccountInfo{
						AccountID: 1002720,
						Name:      "Lint",
					},
				},
				"1002721": {
					Account: AccountInfo{
						AccountID: 1002721,
						Name:      "Try Builder",
					},
				},
				"1002723": {
					Account: AccountInfo{
						AccountID: 1002723,
						Name:      "Service Bot",
						Tags:      []string{"SERVICE_USER"},
					},
				},
			},
		}

		assignees, reviewers := FormatChangeReviewersAndAssignees(change)
		wantAssignees := []string{"Owner Alice", "Human Carol (cc)"}
		if !slices.Equal(assignees, wantAssignees) {
			t.Errorf("assignees mismatch\ngot:  %v\nwant: %v", assignees, wantAssignees)
		}
		wantReviewers := []string{"Human Bob"}
		if !slices.Equal(reviewers, wantReviewers) {
			t.Errorf("reviewers mismatch\ngot:  %v\nwant: %v", reviewers, wantReviewers)
		}
	})
}

func TestAccountInfo_IsServiceAccount(t *testing.T) {
	tests := []struct {
		name string
		acc  AccountInfo
		want bool
	}{
		{
			name: "human_account",
			acc:  AccountInfo{Name: "Alice", Email: "alice@example.com", Username: "alice"},
			want: false,
		},
		{
			name: "non_matching_gserviceaccount_suffix",
			acc:  AccountInfo{Email: "alice@notgserviceaccount.com"},
			want: false,
		},
		{
			name: "service_user_tag",
			acc:  AccountInfo{Name: "CQ Bot Account", Email: "cq@example.com", Tags: []string{"SERVICE_USER"}},
			want: true,
		},
		{
			name: "iam_gserviceaccount_email",
			acc:  AccountInfo{Name: "pigweed-try-builder", Email: "try@pigweed-service-accounts.iam.gserviceaccount.com"},
			want: true,
		},
		{
			name: "system_gserviceaccount_username_with_human_name",
			acc:  AccountInfo{Name: "Lint", Username: "ayeaye@system.gserviceaccount.com"},
			want: true,
		},
		{
			name: "gwsq_alias",
			acc:  AccountInfo{Email: "gwsq-pigweed@google.com"},
			want: true,
		},
		{
			name: "groupagent_prefix",
			acc:  AccountInfo{Name: "Pigweed AI Code Reviewer", Email: "groupagent-pigweed-review@google.com"},
			want: true,
		},
		{
			name: "groupagent_non_review_prefix",
			acc:  AccountInfo{Email: "groupagent-fuchsia-risk@google.com"},
			want: true,
		},
		{
			name: "gwsq_singular_review_alias",
			acc:  AccountInfo{Name: "Sapphire Bluetooth Reviews", Email: "sapphire-review@google.com"},
			want: true,
		},
		{
			name: "gwsq_reviews_alias",
			acc:  AccountInfo{Email: "pigweed-reviews@google.com"},
			want: true,
		},
		{
			name: "gwsq_reviewers_alias",
			acc:  AccountInfo{Email: "fuchsia-reviewers@google.com"},
			want: true,
		},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			if got := tc.acc.IsServiceAccount(); got != tc.want {
				t.Errorf("%+v.IsServiceAccount() = %v, want %v", tc.acc, got, tc.want)
			}
		})
	}
}

func TestGetSelfAccountCached(t *testing.T) {
	cacheDir := filepath.Join(t.TempDir(), "pw_ghish_accounts")
	WithTestCaches(t, TestCacheConfig{PersistentDir: cacheDir})

	var selfCalls int
	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/accounts/self" {
			selfCalls++
			w.Header().Set("Content-Type", "application/json")
			_, _ = w.Write([]byte(")]}'\n{\"_account_id\":100042,\"username\":\"alice\",\"name\":\"Alice Dev\",\"email\":\"alice@example.com\"}\n"))
			return
		}
		http.NotFound(w, r)
	}))
	defer srv.Close()

	client := newTestGerritClient(srv.URL, srv.Client(), "test-gerrit-token", false)

	// 0. PeekSelfAccountCache returns nil on cold cache miss without making RPCs.
	if got := PeekSelfAccountCache("pigweed-review.googlesource.com"); got != nil {
		t.Fatalf("PeekSelfAccountCache on cold cache = %+v, want nil", got)
	}
	if selfCalls != 0 {
		t.Fatalf("selfCalls after cold PeekSelfAccountCache = %d, want 0", selfCalls)
	}

	// An unauthenticated client cannot have a self account; no request.
	anon := NewGerritClientWithHTTP(srv.URL, srv.Client(), GerritAuth{})
	if acc, err := GetSelfAccountCached(t.Context(), anon, "pigweed-review.googlesource.com"); err == nil || acc != nil {
		t.Fatalf("GetSelfAccountCached(unauthenticated) = (%+v, %v), want error", acc, err)
	}
	if selfCalls != 0 {
		t.Fatalf("selfCalls after unauthenticated GetSelfAccountCached = %d, want 0", selfCalls)
	}

	// 1. First call fetches from Gerrit and writes accounts.json to disk.
	acc1, err := GetSelfAccountCached(t.Context(), client, "pigweed-review.googlesource.com")
	if err != nil {
		t.Fatalf("GetSelfAccountCached first call failed: %v", err)
	}
	if acc1 == nil || acc1.AccountID != 100042 || acc1.Username != "alice" {
		t.Fatalf("acc1 = %+v, want AccountID=100042 Username=alice", acc1)
	}
	if selfCalls != 1 {
		t.Fatalf("selfCalls = %d, want 1", selfCalls)
	}

	dirInfo, err := os.Stat(cacheDir)
	if err != nil {
		t.Fatalf("os.Stat(cacheDir) failed: %v", err)
	}
	if perm := dirInfo.Mode().Perm(); perm != 0o700 {
		t.Errorf("cacheDir perm = %o, want 0700", perm)
	}
	fileInfo, err := os.Stat(filepath.Join(cacheDir, "accounts.json"))
	if err != nil {
		t.Fatalf("os.Stat(accounts.json) failed: %v", err)
	}
	if perm := fileInfo.Mode().Perm(); perm != 0o600 {
		t.Errorf("accounts.json perm = %o, want 0600", perm)
	}

	// 2. Clear in-memory cache to force reading from accounts.json on disk,
	// then verify PeekSelfAccountCache, CachedSelfAccountRef, and GetSelfAccountCached hit disk with zero RPCs.
	defaultAccountCache.ResetMemory()
	if peeked := PeekSelfAccountCache("https://pigweed-review.googlesource.com"); peeked == nil || peeked.AccountID != 100042 {
		t.Fatalf("PeekSelfAccountCache on warm disk cache = %+v, want AccountID=100042", peeked)
	}
	if peeked := PeekSelfAccountCache("sso://pigweed/pigweed/pigweed"); peeked == nil || peeked.AccountID != 100042 {
		t.Fatalf("PeekSelfAccountCache(sso://...) = %+v, want AccountID=100042", peeked)
	}
	cmd := &cobra.Command{}
	SetConfig(cmd, &Config{Host: "https://pigweed-review.googlesource.com"})
	if ref, acc := CachedSelfAccountRef(t.Context(), cmd, client); ref != "100042" || acc == nil || acc.AccountID != 100042 {
		t.Fatalf("CachedSelfAccountRef(authenticated) = (%q, %+v), want (\"100042\", AccountID=100042)", ref, acc)
	}
	if ref, acc := CachedSelfAccountRef(t.Context(), cmd, anon); ref != "self" || acc != nil {
		t.Fatalf("CachedSelfAccountRef(unauthenticated) = (%q, %+v), want (\"self\", nil)", ref, acc)
	}
	if ref, acc := CachedSelfAccountRef(t.Context(), cmd, nil); ref != "self" || acc != nil {
		t.Fatalf("CachedSelfAccountRef(nil) = (%q, %+v), want (\"self\", nil)", ref, acc)
	}
	acc2, err := GetSelfAccountCached(t.Context(), client, "https://pigweed-review.googlesource.com")
	if err != nil {
		t.Fatalf("GetSelfAccountCached second call failed: %v", err)
	}
	if acc2 == nil || acc2.AccountID != 100042 || acc2.Email != "alice@example.com" {
		t.Fatalf("acc2 = %+v, want AccountID=100042 Email=alice@example.com", acc2)
	}
	if selfCalls != 1 {
		t.Errorf("selfCalls after disk cache hit = %d, want 1", selfCalls)
	}

	// 3. Loopback host bypasses cache.
	if peeked := PeekSelfAccountCache(srv.URL); peeked != nil {
		t.Errorf("PeekSelfAccountCache(loopback) = %+v, want nil", peeked)
	}
	if _, err := GetSelfAccountCached(t.Context(), client, srv.URL); err != nil {
		t.Fatalf("GetSelfAccountCached loopback call failed: %v", err)
	}
	if selfCalls != 2 {
		t.Errorf("selfCalls after loopback call = %d, want 2", selfCalls)
	}
}

func TestSelfAccountCache_DomainInvariants(t *testing.T) {
	baseTime := time.Unix(1700000000, 0).UTC()

	t.Run("24h TTL clock-skew rejection and AccountID > 0 invariant", func(t *testing.T) {
		dir := filepath.Join(t.TempDir(), "cache")
		curNow := baseTime
		WithTestCaches(t, TestCacheConfig{
			PersistentDir: dir,
			Now:           func() time.Time { return curNow },
		})
		acc := AccountInfo{AccountID: 77, Username: "bob"}

		curNow = baseTime.Add(-selfAccountCacheTTL)
		tryWriteSelfAccountCache("expired-host.example.com", acc)
		curNow = baseTime
		if got := PeekSelfAccountCache("expired-host.example.com"); got != nil {
			t.Errorf("entry at exact TTL boundary = %+v, want nil", got)
		}

		curNow = baseTime.Add(-(selfAccountCacheTTL - time.Second))
		tryWriteSelfAccountCache("fresh-host.example.com", acc)
		curNow = baseTime
		defaultAccountCache.ResetMemory()
		if got := PeekSelfAccountCache("fresh-host.example.com"); got == nil || got.AccountID != 77 {
			t.Errorf("entry at TTL-1s = %+v, want AccountID=77", got)
		}

		// Future timestamp (>24h ahead of curNow) is rejected as clock skew.
		curNow = baseTime.Add(10 * time.Second)
		tryWriteSelfAccountCache("future-host.example.com", acc)
		curNow = baseTime
		defaultAccountCache.ResetMemory()
		if got := PeekSelfAccountCache("future-host.example.com"); got != nil {
			t.Errorf("entry with future timestamp = %+v, want nil", got)
		}

		// AccountID <= 0 is never cached.
		tryWriteSelfAccountCache("zero-id.example.com", AccountInfo{AccountID: 0, Username: "ghost"})
		if got := PeekSelfAccountCache("zero-id.example.com"); got != nil {
			t.Errorf("entry with AccountID <= 0 = %+v, want nil", got)
		}
	})

	t.Run("GHISH_CACHE=0 and GHISH_ACCOUNT_CACHE=0 disable disk persistence", func(t *testing.T) {
		for _, envVar := range []string{"GHISH_CACHE", selfAccountCacheEnvVar} {
			t.Run(envVar, func(t *testing.T) {
				dir := filepath.Join(t.TempDir(), "seeded")
				WithTestCaches(t, TestCacheConfig{PersistentDir: dir})
				tryWriteSelfAccountCache("pigweed-review.googlesource.com", AccountInfo{AccountID: 42})
				defaultAccountCache.ResetMemory()

				t.Setenv(envVar, "0")
				if got := PeekSelfAccountCache("pigweed-review.googlesource.com"); got != nil {
					t.Errorf("PeekSelfAccountCache with %s=0 = %+v, want nil (disk ignored)", envVar, got)
				}
				notCreated := filepath.Join(t.TempDir(), "disabled")
				WithTestCaches(t, TestCacheConfig{PersistentDir: notCreated})
				tryWriteSelfAccountCache("pigweed-review.googlesource.com", AccountInfo{AccountID: 43})
				if got := PeekSelfAccountCache("pigweed-review.googlesource.com"); got == nil || got.AccountID != 43 {
					t.Errorf("in-process PeekSelfAccountCache with %s=0 = %+v, want AccountID=43", envVar, got)
				}
				if _, err := os.Stat(notCreated); !errors.Is(err, os.ErrNotExist) {
					t.Errorf("expected %s=0 never to touch disk at %s, stat err = %v", envVar, notCreated, err)
				}
			})
		}
	})
}
