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
	"net/http"
	"os"
	"strings"
	"testing"

	"github.com/spf13/cobra"
)

func TestAuthStatus_AllHealthyGoogler(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnJSON("GET", "/accounts/self", http.StatusOK, map[string]any{
		"_account_id": 1001,
		"name":        "Keir Mierle",
		"email":       "keir@google.com",
	})

	WithHermeticAuth(t, AuthResolvers{
		LookPath: func(file string) (string, error) {
			if file == "gosso" {
				return "/usr/bin/gosso", nil
			}
			return "", fmt.Errorf("not found")
		},
		IssueTrackerToken: func(ctx context.Context) (string, string, error) {
			return "it-tok", "luci-auth token", nil
		},
	})

	output, err := executeCommand(RootCmd, "auth", "status", "--auth-mode", "googler")
	if err != nil {
		t.Fatalf("expected auth status to succeed, got error: %v\nOutput:\n%s", err, output)
	}

	for _, want := range []string{
		"Authentication Mode: googler",
		"Keir Mierle <keir@google.com> (account #1001)",
		"(LUCI Buildbucket & LogDog)",
		"issuetracker.corp.googleapis.com (Google Issue Tracker)",
		"gosso + luci-auth token",
		"Verdict: authenticated (googler mode; all required services healthy)",
		"Next:    gh pr status",
	} {
		if !strings.Contains(output, want) {
			t.Errorf("output missing %q:\n%s", want, output)
		}
	}

	t.Run("reports Buganizer unauthenticated when gosso is not in PATH", func(t *testing.T) {
		WithHermeticAuth(t, AuthResolvers{
			IssueTrackerToken: func(ctx context.Context) (string, string, error) {
				return "it-tok", "luci-auth token", nil
			},
		})
		out, err := executeCommand(RootCmd, "auth", "status", "--auth-mode", "googler", "--json", "buganizer")
		if err != nil {
			t.Fatalf("unexpected error: %v\nOutput:\n%s", err, out)
		}
		var parsed struct {
			Buganizer ServiceAuthStatus `json:"buganizer"`
		}
		if err := json.Unmarshal([]byte(out), &parsed); err != nil {
			t.Fatalf("json.Unmarshal: %v", err)
		}
		if parsed.Buganizer.Authenticated || parsed.Buganizer.Method != "none" || !strings.Contains(parsed.Buganizer.Message, "gosso not found in PATH") || !strings.Contains(parsed.Buganizer.Remediation, "sudo mule install gosso") || !strings.Contains(parsed.Buganizer.Remediation, "sudo apt install gosso") {
			t.Errorf("unexpected Buganizer status when gosso missing: %+v", parsed.Buganizer)
		}
	})
}

func TestAuthStatus_JSON(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnJSON("GET", "/accounts/self", http.StatusOK, map[string]any{
		"_account_id": 1001,
		"name":        "Keir Mierle",
		"email":       "keir@google.com",
	})

	WithHermeticAuth(t, AuthResolvers{
		IssueTrackerToken: func(ctx context.Context) (string, string, error) {
			return "it-tok", "luci-auth token", nil
		},
	})

	output, err := executeCommand(RootCmd, "auth", "status", "--auth-mode", "googler", "--json", "mode,healthy,gerrit")
	if err != nil {
		t.Fatalf("unexpected error: %v\nOutput:\n%s", err, output)
	}

	var parsed map[string]any
	if err := json.Unmarshal([]byte(output), &parsed); err != nil {
		t.Fatalf("failed to parse JSON output: %v\nOutput:\n%s", err, output)
	}
	if parsed["mode"] != "googler" || parsed["healthy"] != true {
		t.Errorf("unexpected JSON payload: %+v", parsed)
	}

	// Unknown JSON field should fail fast
	_, err = executeCommand(RootCmd, "auth", "status", "--auth-mode", "googler", "--json", "unknownField")
	if err == nil || !strings.Contains(err.Error(), "Unknown JSON field") {
		t.Errorf("expected unknown JSON field error, got: %v", err)
	}
}

func TestAuthStatus_GooglerFailsWithExitCode4WhenLUCIUnauthenticated(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnJSON("GET", "/accounts/self", http.StatusOK, map[string]any{
		"_account_id": 1001,
		"name":        "Keir Mierle",
		"email":       "keir@google.com",
	})

	WithHermeticAuth(t, AuthResolvers{
		LUCIToken: func(ctx context.Context) (string, string, error) {
			return "", "", fmt.Errorf("interactive login required")
		},
		IssueTrackerToken: func(ctx context.Context) (string, string, error) {
			return "it-tok", "luci-auth token", nil
		},
	})

	output, err := executeCommand(RootCmd, "auth", "status", "--auth-mode", "googler")
	if err == nil {
		t.Fatalf("expected error when LUCI token is missing in googler mode, got nil\nOutput:\n%s", output)
	}
	if ExitCodeFor(err) != ExitCodeAuth {
		t.Errorf("ExitCodeFor(err) = %d, want %d", ExitCodeFor(err), ExitCodeAuth)
	}
	if !strings.Contains(err.Error(), "luci-auth login") {
		t.Errorf("expected luci-auth login remediation in error, got: %v", err)
	}

	t.Run("omits gcert remediation on GOOGLE_ROLE=laptop even when sso-cred-helper is installed", func(t *testing.T) {
		for _, tc := range []struct {
			name      string
			lsb       string
			wantGcert bool
		}{
			{name: "desktop", lsb: "GOOGLE_ROLE=desktop\n", wantGcert: true},
			{name: "laptop", lsb: "GOOGLE_ROLE=laptop\n", wantGcert: false},
		} {
			t.Run(tc.name, func(t *testing.T) {
				withHostRoleForTest(t, "linux", tc.lsb, true)
				WithHermeticAuth(t, AuthResolvers{
					LookPath: func(file string) (string, error) {
						if file == ssoCredHelperPath {
							return ssoCredHelperPath, nil
						}
						return "", os.ErrNotExist
					},
					LUCIToken: func(context.Context) (string, string, error) {
						return "", "", errors.New("not logged in")
					},
					IssueTrackerToken: func(context.Context) (string, string, error) {
						return "", "", errors.New("not logged in")
					},
				})
				out, runErr := executeCommand(RootCmd, "auth", "status", "--auth-mode", "googler")
				if runErr == nil {
					t.Fatalf("expected error, got nil\nOutput:\n%s", out)
				}
				if got := strings.Contains(out, "Run 'gcert'"); got != tc.wantGcert {
					t.Errorf("output contains \"Run 'gcert'\" = %v, want %v:\n%s", got, tc.wantGcert, out)
				}
			})
		}
	})
}

// TestAuthStatus_AccountIDOnly checks that an account with only an ID is
// labeled once, not as "account #N (account #N)".
func TestAuthStatus_AccountIDOnly(t *testing.T) {
	NewMockGerritServer(t).OnAccountSelf(1001)

	WithHermeticAuth(t, AuthResolvers{
		LookPath: func(file string) (string, error) {
			if file == "gosso" {
				return "/usr/bin/gosso", nil
			}
			return "", fmt.Errorf("not found")
		},
		IssueTrackerToken: func(ctx context.Context) (string, string, error) {
			return "it-tok", "luci-auth token", nil
		},
	})

	output, err := executeCommand(RootCmd, "auth", "status", "--auth-mode", "googler")
	if err != nil {
		t.Fatalf("expected auth status to succeed, got error: %v\nOutput:\n%s", err, output)
	}
	if !strings.Contains(output, "as account #1001") {
		t.Errorf("expected output to contain %q, got:\n%s", "as account #1001", output)
	}
	if strings.Contains(output, "account #1001 (account #1001)") {
		t.Errorf("expected the account ID only once, got:\n%s", output)
	}
}

func TestAuthStatus_CommunityModeHealthyWithoutLUCIToken(t *testing.T) {
	server := NewMockGerritServer(t)
	server.OnJSON("GET", "/accounts/self", http.StatusOK, map[string]any{
		"_account_id": 2002,
		"name":        "External Contributor",
		"email":       "contributor@example.com",
	})

	WithHermeticAuth(t, AuthResolvers{
		LUCIToken: func(ctx context.Context) (string, string, error) {
			return "", "", fmt.Errorf("luci-auth not found")
		},
		IssueTrackerToken: func(ctx context.Context) (string, string, error) {
			return "", "", fmt.Errorf("luci-auth not found")
		},
	})

	output, err := executeCommand(RootCmd, "auth", "status", "--auth-mode", "community")
	if err != nil {
		t.Fatalf("expected community auth status to succeed when Gerrit is authenticated, got: %v\nOutput:\n%s", err, output)
	}
	if !strings.Contains(output, "Authentication Mode: community") || !strings.Contains(output, "External Contributor") || !strings.Contains(output, "View or file issues on the web at https://") {
		t.Errorf("unexpected output:\n%s", output)
	}
	for _, internalTool := range []string{"sso_client", "gosso", "mule", "gcert"} {
		if strings.Contains(output, internalTool) {
			t.Errorf("community auth status output leaked internal Corp tool %q:\n%s", internalTool, output)
		}
	}
}

func TestAuthStatus_CommunityModeUnauthenticatedGerrit(t *testing.T) {
	server := NewMockGerritServer(t).UseResolvedAuth()
	server.OnJSON("GET", "/accounts/self", http.StatusForbidden, map[string]any{
		"message": "Auth required",
	})

	t.Setenv("HOME", t.TempDir())

	WithHermeticAuth(t, AuthResolvers{
		LUCIToken: func(ctx context.Context) (string, string, error) {
			return "", "", fmt.Errorf("luci-auth not found")
		},
		IssueTrackerToken: func(ctx context.Context) (string, string, error) {
			return "", "", fmt.Errorf("luci-auth not found")
		},
	})

	output, err := executeCommand(RootCmd, "auth", "status", "--auth-mode", "community")
	if err == nil {
		t.Fatalf("expected community auth status to return ExitCodeAuth when Gerrit is unauthenticated, got nil\nOutput:\n%s", output)
	}
	if ExitCodeFor(err) != ExitCodeAuth {
		t.Errorf("ExitCodeFor(err) = %d, want %d", ExitCodeFor(err), ExitCodeAuth)
	}
	if !strings.Contains(output, "No Gerrit credentials configured") {
		t.Errorf("expected friendly unauthenticated Gerrit message in community mode, got:\n%s", output)
	}
	if !strings.Contains(output, "Verdict: unauthenticated (community mode; login required)") || !strings.Contains(output, "Next:") {
		t.Errorf("expected unauthenticated Verdict and Next in output, got:\n%s", output)
	}

	t.Run("HTTP 400 surfaces first-time Gerrit account and CLA instructions", func(t *testing.T) {
		for _, mode := range []string{"community", "googler"} {
			t.Run(mode, func(t *testing.T) {
				server := NewMockGerritServer(t).UseResolvedAuth()
				server.OnJSON("GET", "/accounts/self", http.StatusBadRequest, map[string]any{
					"message": "Account does not exist",
				})
				WithHermeticAuth(t, AuthResolvers{
					GerritToken: func(ctx context.Context) (string, string, error) {
						return "valid-oauth-tok", "luci-auth", nil
					},
					LUCIToken: func(ctx context.Context) (string, string, error) {
						return "valid-luci-tok", "luci-auth", nil
					},
					IssueTrackerToken: func(ctx context.Context) (string, string, error) {
						return "valid-bug-tok", "luci-auth", nil
					},
				})

				out400, err400 := executeCommand(RootCmd, "auth", "status", "--auth-mode", mode)
				if err400 == nil {
					t.Fatalf("expected error on HTTP 400, got nil\nOutput:\n%s", out400)
				}
				if got := ExitCodeFor(err400); got != ExitCodeAuth {
					t.Errorf("ExitCodeFor(err400) = %d, want %d", got, ExitCodeAuth)
				}
				wantRemediation := fmt.Sprintf("Visit https://%s in a browser and click 'Sign in' once to create your Gerrit account, and sign the CLA at https://cla.developers.google.com/", CleanGerritHost(server.URL))
				for _, want := range []string{
					"No Gerrit account found",
					wantRemediation,
				} {
					if !strings.Contains(out400, want) {
						t.Errorf("expected output to contain %q, got:\n%s", want, out400)
					}
				}
				if strings.Contains(out400, "Run 'gcert'") || strings.Contains(out400, "luci-auth login") {
					t.Errorf("HTTP 400 account remediation was overwritten by generic login hint:\n%s", out400)
				}
			})
		}
	})
}

func TestAuthStatus_GerritUnauthenticatedMatrix(t *testing.T) {
	const (
		googleHost    = "pigweed-review.googlesource.com"
		nonGoogleHost = "gerrit.example.org"
		luciCause     = "luci-auth not found (searched PATH, /x/luci-auth)"
	)
	googlerLoginStep := fmt.Sprintf("Run '%s'", luciAuthLoginCommand(AuthModeGoogler))
	communityLoginStep := fmt.Sprintf("Run '%s'", luciAuthLoginCommand(AuthModeCommunity))
	const (
		gcertStep     = "Run 'gcert' (with sso-cred-helper)"
		nonGoogleStep = "Only Google-hosted Gerrit (*.googlesource.com) authentication is supported; use --auth-mode=community for anonymous reads"
	)

	for _, tc := range []struct {
		name             string
		mode             string
		host             string
		hasSSOCredHelper bool
		wantMessage      string
		wantRemediation  string
	}{
		{
			name:            "googler/google without sso-cred-helper",
			mode:            "googler",
			host:            googleHost,
			wantMessage:     fmt.Sprintf("Gerrit authentication required in googler mode (--auth-mode=googler): no Gerrit credentials found for %s (%s).", googleHost, luciCause),
			wantRemediation: googlerLoginStep,
		},
		{
			name:             "googler/google with sso-cred-helper",
			mode:             "googler",
			host:             googleHost,
			hasSSOCredHelper: true,
			wantMessage:      fmt.Sprintf("Gerrit authentication required in googler mode (--auth-mode=googler): no Gerrit credentials found for %s (%s).", googleHost, luciCause),
			wantRemediation:  gcertStep + "; " + googlerLoginStep,
		},
		{
			name:            "community/google includes cause in message",
			mode:            "community",
			host:            googleHost,
			wantMessage:     fmt.Sprintf("No Gerrit credentials configured for %s (%s; public changes readable, login required to push or review)", googleHost, luciCause),
			wantRemediation: communityLoginStep,
		},
		{
			name:             "googler/non-google advises community mode",
			mode:             "googler",
			host:             nonGoogleHost,
			hasSSOCredHelper: true,
			wantMessage:      fmt.Sprintf("Gerrit host %s is not a Google-hosted Gerrit (*.googlesource.com); ghish only sends luci-auth tokens to Google hosts.", nonGoogleHost),
			wantRemediation:  nonGoogleStep,
		},
		{
			name:             "community/non-google includes cause and advises community mode",
			mode:             "community",
			host:             nonGoogleHost,
			hasSSOCredHelper: true,
			wantMessage:      fmt.Sprintf("No Gerrit credentials configured for %s (%s; public changes readable, login required to push or review)", nonGoogleHost, errNonGoogleGerritHost),
			wantRemediation:  nonGoogleStep,
		},
	} {
		t.Run(tc.name, func(t *testing.T) {
			resolvers := AuthResolvers{
				GerritToken: func(ctx context.Context) (string, string, error) {
					return "", "", errors.New(luciCause)
				},
			}
			if tc.hasSSOCredHelper {
				resolvers.LookPath = onPath(ssoCredHelperPath, ssoCredHelperPath)
			}
			WithHermeticAuth(t, resolvers)
			SetupMockConfig(t, &MockGitRunner{})
			SetMockGerritClient(t, func(ctx context.Context, cmd *cobra.Command) (*GerritClient, error) {
				cfg := GetConfig(cmd)
				if ctx.Value(configKey) == nil {
					ctx = context.WithValue(ctx, configKey, cfg)
				}
				gerritURL, err := cfg.GerritURL(ctx)
				if err != nil {
					return nil, err
				}
				return newGerritClientForURL(ctx, gerritURL, &http.Client{
					Transport: gerritStatusTransport(http.StatusForbidden, "Authentication required\n", nil),
				})
			})

			var stdout, stderr bytes.Buffer
			err := executeCommandIO(RootCmd, nil, &stdout, &stderr, "auth", "status", "--json", "--auth-mode", tc.mode, "--host", tc.host)
			if ExitCodeFor(err) != ExitCodeAuth {
				t.Fatalf("ExitCodeFor(err) = %d, want %d (err: %v)\nStdout:\n%s\nStderr:\n%s", ExitCodeFor(err), ExitCodeAuth, err, stdout.String(), stderr.String())
			}
			var report AuthStatusReport
			if uErr := json.Unmarshal(stdout.Bytes(), &report); uErr != nil {
				t.Fatalf("json.Unmarshal: %v\nStdout:\n%s\nStderr:\n%s", uErr, stdout.String(), stderr.String())
			}
			if report.Gerrit.Authenticated || report.Gerrit.Method != "none" {
				t.Errorf("gerrit = (authenticated=%v, method=%q), want (false, \"none\")", report.Gerrit.Authenticated, report.Gerrit.Method)
			}
			if report.Gerrit.Message != tc.wantMessage {
				t.Errorf("gerrit.message = %q, want %q", report.Gerrit.Message, tc.wantMessage)
			}
			if report.Gerrit.Remediation != tc.wantRemediation {
				t.Errorf("gerrit.remediation = %q, want %q", report.Gerrit.Remediation, tc.wantRemediation)
			}
		})
	}
}

func TestAuthStatus_NoneModeJSON(t *testing.T) {
	output, err := executeCommand(RootCmd, "auth", "status", "--auth-mode", "none", "--json")
	if err != nil {
		t.Fatalf("expected none mode auth status to succeed, got: %v\nOutput:\n%s", err, output)
	}
	var report AuthStatusReport
	if err := json.Unmarshal([]byte(output), &report); err != nil {
		t.Fatalf("failed to parse JSON: %v\nRaw:\n%s", err, output)
	}
	if report.Mode != AuthModeNone {
		t.Errorf("mode = %q, want %q", report.Mode, AuthModeNone)
	}
	if !report.Healthy {
		t.Errorf("expected Healthy=true in none mode, got false")
	}
	if report.Authenticated {
		t.Errorf("expected Authenticated=false in none mode, got true")
	}
	if report.Gerrit.Method != "none" || report.LUCI.Method != "none" || report.Buganizer.Method != "none" {
		t.Errorf("expected all service methods to be 'none', got gerrit=%q luci=%q buganizer=%q",
			report.Gerrit.Method, report.LUCI.Method, report.Buganizer.Method)
	}
}

func TestView_SurfacesLUCIAuthErrorInGooglerMode(t *testing.T) {
	NewMockGerritServer(t).OnDefaultChange(12345)

	WithHermeticAuth(t, AuthResolvers{
		LUCIToken: func(ctx context.Context) (string, string, error) {
			return "", "", NewExitCodeError(ExitCodeAuth, "no token")
		},
	})

	output, err := executeCommand(RootCmd, "pr", "view", "12345", "--auth-mode", "googler")
	if err != nil {
		t.Fatalf("unexpected error from pr view: %v\nOutput:\n%s", err, output)
	}
	if !strings.Contains(output, "LUCI authentication required") {
		t.Errorf("expected pr view to surface LUCI authentication required in Checks line, got:\n%s", output)
	}
}

func runRigAuthStatusJSON(t *testing.T, rig *corpSSOTestRig) (AuthStatusReport, error) {
	t.Helper()
	NewMockGit(t)
	SetAuthResolvers(AuthResolvers{
		LUCIToken:         func(context.Context) (string, string, error) { return "luci-ok", "luci-auth", nil },
		IssueTrackerToken: func(context.Context) (string, string, error) { return "it-ok", "luci-auth", nil },
	})
	SetMockGerritClient(t, func(ctx context.Context, cmd *cobra.Command) (*GerritClient, error) {
		cfg := GetConfig(cmd)
		if cfg == nil {
			cfg = &Config{Host: HostFlag, Git: DefaultGitRunner}
		}
		gerritURL, err := cfg.GerritURL(ctx)
		if err != nil {
			return nil, err
		}
		return newGerritClientForURL(ctx, gerritURL, &http.Client{Transport: rig.directRT})
	})
	var stdout, stderr bytes.Buffer
	err := executeCommandIO(RootCmd, nil, &stdout, &stderr, "auth", "status", "--host", rig.canonHost, "--auth-mode", "googler", "--json")
	var report AuthStatusReport
	if uerr := json.Unmarshal(stdout.Bytes(), &report); uerr != nil {
		t.Fatalf("json.Unmarshal (err=%v): %v\nStdout:\n%s\nStderr:\n%s", err, uerr, stdout.String(), stderr.String())
	}
	return report, err
}

func TestAuthStatus_CorpSSO(t *testing.T) {
	t.Run("Corp SSO active", func(t *testing.T) {
		rig := newCorpSSOTestRig(t, corpSSORigOpts{})
		report, err := runRigAuthStatusJSON(t, rig)
		if err != nil || !report.Healthy || !report.Gerrit.Authenticated || report.Gerrit.Method != "corp-sso" ||
			report.Gerrit.Warning != "" || rig.luciCalls.Load() != 0 || rig.directCalls.Load() != 0 {
			t.Errorf("err=%v report.Gerrit=%+v luci=%d direct=%d",
				err, report.Gerrit, rig.luciCalls.Load(), rig.directCalls.Load())
		}
	})

	t.Run("runtime fallback updates Method and renders warning", func(t *testing.T) {
		rig := newCorpSSOTestRig(t, corpSSORigOpts{
			proxyHandler: func(w http.ResponseWriter, _ *http.Request) { w.WriteHeader(http.StatusBadGateway) },
		})
		report, err := runRigAuthStatusJSON(t, rig)
		if err != nil || report.Gerrit.Method != "token (luci-auth)" || !strings.Contains(report.Gerrit.Warning, "Corp SSO is not in use") {
			t.Errorf("err=%v report.Gerrit=%+v, want token (luci-auth) with Corp SSO warning", err, report.Gerrit)
		}
		textOut, textErr := executeCommand(RootCmd, "auth", "status", "--host", rig.canonHost, "--auth-mode", "googler")
		if textErr != nil || !strings.Contains(textOut, "Warning: Corp SSO is not in use") || !strings.Contains(textOut, "- Method: token (luci-auth)") {
			t.Errorf("text auth status err=%v, output:\n%s", textErr, textOut)
		}
	})

	t.Run("unauthenticated corp-only host suppresses warning and recommends gcert", func(t *testing.T) {
		rig := newCorpSSOTestRig(t, corpSSORigOpts{
			mintErr: fmt.Errorf("gcert expired"),
			luciErr: fmt.Errorf("not logged in"),
		})
		defaultHostCache.MarkCorpOnly(rig.canonHost)
		report, err := runRigAuthStatusJSON(t, rig)
		if ExitCodeFor(err) != ExitCodeAuth || report.Gerrit.Authenticated || report.Gerrit.Warning != "" {
			t.Errorf("err=%v report.Gerrit=%+v, want ExitCodeAuth unauthenticated with empty Warning", err, report.Gerrit)
		}
		if !strings.Contains(report.Gerrit.Remediation, "gcert") || strings.Contains(report.Gerrit.Remediation, "luci-auth login") {
			t.Errorf("Remediation = %q, want gcert without luci-auth login", report.Gerrit.Remediation)
		}
	})
}

func TestAuthStatus_EmptyGerritHost(t *testing.T) {
	SetMockGit(t, &MockGitRunner{})
	WithHermeticAuth(t, AuthResolvers{
		LUCIToken: func(context.Context) (string, string, error) { return "luci-ok", "luci-auth", nil },
	})

	for _, tc := range []struct {
		mode     string
		wantCode int
	}{
		{mode: "none", wantCode: 0},
		{mode: "googler", wantCode: ExitCodeAuth},
		{mode: "community", wantCode: ExitCodeAuth},
	} {
		t.Run(tc.mode, func(t *testing.T) {
			ResetAuthTokenCaches()
			t.Cleanup(ResetAuthTokenCaches)
			var stdout, stderr bytes.Buffer
			err := executeCommandIO(RootCmd, nil, &stdout, &stderr, "auth", "status", "--auth-mode", tc.mode)
			if ExitCodeFor(err) != tc.wantCode {
				t.Fatalf("ExitCodeFor(%v) = %d, want %d\nstdout:\n%s", err, ExitCodeFor(err), tc.wantCode, stdout.String())
			}
			out := stdout.String()
			for _, bad := range []string{" (Gerrit)", "Gerrit ()", "to  ("} {
				if strings.Contains(out, bad) || (err != nil && strings.Contains(err.Error(), bad)) {
					t.Errorf("unexpected %q in output/error:\nstdout:\n%s\nerr: %v", bad, out, err)
				}
			}
			if !strings.Contains(out, "\nGerrit\n") {
				t.Errorf("expected bare 'Gerrit' service header in stdout:\n%s", out)
			}
		})
	}
}
