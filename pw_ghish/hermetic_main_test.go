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

//go:build !live

package pw_ghish

import (
	"context"
	"fmt"
	"io"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

type failClosedGitRunner struct{}

func (failClosedGitRunner) Run(_ context.Context, _, _ io.Writer, args ...string) error {
	return fmt.Errorf("hermetic test: unexpected git %s (use NewMockGit or newTestGitRepo)", strings.Join(args, " "))
}

// TestMain runs every unit test with fail-closed credentials, git, and network
// so a test that forgets to mock auth or git can never run git, luci-auth,
// gosso, bb, or the Busytown accelerators against the host environment, read
// the developer's tokens, or reach a real server. Tests that need credentials
// install mocks with WithHermeticAuth; tests that need git use NewMockGit or
// newTestGitRepo. The live suite (-tags=live) has no TestMain and uses real
// credentials.
func TestMain(m *testing.M) {
	for _, v := range hermeticAuthEnvVars {
		os.Unsetenv(v)
	}
	hermeticHomeDir, err := os.MkdirTemp("", "ghish-hermetic-home-*")
	if err != nil {
		fmt.Fprintf(os.Stderr, "hermetic test: MkdirTemp: %v\n", err)
		os.Exit(1)
	}
	os.Setenv("HOME", hermeticHomeDir)
	os.Setenv("XDG_CONFIG_HOME", filepath.Join(hermeticHomeDir, ".config"))
	// Clear coding-agent variables so that --agent's auto-detection behaves
	// the same whether or not tests run under an agent.
	for _, v := range agentEnvVars {
		os.Unsetenv(v)
	}
	// Ignore the developer's global and system git config so auth-mode
	// auto-detection never sees their user.email.
	os.Setenv("GIT_CONFIG_GLOBAL", os.DevNull)
	os.Setenv("GIT_CONFIG_NOSYSTEM", "1")
	// httptest Gerrit servers are loopback; let them receive the (mocked)
	// luci-auth token. TestResolveGerritAuth_LoopbackNotMintedInProduction
	// covers the production default.
	isGerritAutoAuthHost = func(h string) bool {
		return isGoogleGerritHost(h) || isLoopbackHost(h)
	}
	runtimeGOOS = "linux"
	lsbReleasePath = "/nonexistent/hermetic-lsb-release"
	// Keep commands from walking up out of pw_ghish/ into the host checkout's
	// .ghish.toml unless a test explicitly sets Config.CWD or MockCWD.
	defaultWorkingDir = func() (string, error) { return "", nil }
	setCacheEnv(hermeticCacheEnv())
	DefaultGitRunner = failClosedGitRunner{}
	failClosed := failClosedAuthResolvers()
	SetAuthResolvers(failClosed)
	// `bb` and the Busytown accelerators (fetch_artifact, ants_cli) carry the
	// developer's LUCI and LOAS credentials, so tests must stub them.
	SetRerunExecForTesting(failClosed.LookPath, func(ctx context.Context, name string, args []string, stdout, stderr io.Writer) error {
		return fmt.Errorf("hermetic test: unexpected command %s", name)
	})
	defaultBusytownFileExists = func(string) bool { return false }
	defaultBusytownExecCommand = failClosed.CommandRunner
	newBusytownProvider := NewBusytownProvider
	NewBusytownProvider = func() *BusytownProvider {
		p := newBusytownProvider()
		p.FileExistsFn = defaultBusytownFileExists
		p.ExecCommandFn = defaultBusytownExecCommand
		return p
	}
	http.DefaultTransport = &loopbackOnlyTransport{
		inner:       http.DefaultTransport,
		logRefusals: true,
	}
	code := m.Run()
	_ = os.RemoveAll(hermeticHomeDir)
	os.Exit(code)
}

func TestHermeticDefaults_FailClosed(t *testing.T) {
	ResetAuthTokenCaches()
	t.Cleanup(ResetAuthTokenCaches)
	ctx := t.Context()

	for _, tc := range []struct {
		name string
		fn   func() error
	}{
		{"LookPath", func() error { _, err := LookPath("luci-auth"); return err }},
		{"DefaultGitRunner", func() error { return DefaultGitRunner.Run(ctx, io.Discard, io.Discard, "status") }},
		{"OAuthTokenCommandRunner", func() error { _, err := OAuthTokenCommandRunner(ctx, "luci-auth", "token"); return err }},
		{"gossoCookieJarRunner", func() error { _, err := gossoCookieJarRunner(ctx, "gosso"); return err }},
		{"SafeHTTPTransportCorpSSO", func() error {
			req, _ := http.NewRequestWithContext(ctx, http.MethodGet, "http://example-internal-review"+gobCorpDomainSuffix+"/a/accounts/self", nil)
			markCorpSSORequest(req)
			resp, err := (&safeHTTPTransport{}).RoundTrip(req)
			if resp != nil {
				resp.Body.Close()
			}
			return err
		}},
		{"DefaultGerritToken", func() error { _, _, err := DefaultGerritToken(ctx); return err }},
		{"LUCITokenResolver", func() error { _, _, err := LUCITokenResolver(ctx); return err }},
		{"AndroidBuildTokenResolver", func() error { _, err := AndroidBuildTokenResolver(ctx); return err }},
		{"IssueTrackerTokenResolver", func() error { _, _, err := IssueTrackerTokenResolver(ctx); return err }},
		{"DefaultRerunCheck", func() error { return DefaultRerunCheck(ctx, "bb add foo", "", io.Discard, io.Discard) }},
		{"BusytownExecCommandFn", func() error { _, err := NewBusytownProvider().ExecCommandFn(ctx, AntsCLIBinPath); return err }},
	} {
		if err := tc.fn(); err == nil {
			t.Errorf("%s succeeded, want fail-closed error", tc.name)
		}
	}
	if NewBusytownProvider().FileExistsFn(FetchArtifactBinPath) {
		t.Errorf("NewBusytownProvider().FileExistsFn(%q) = true, want false", FetchArtifactBinPath)
	}
	tmp700 := t.TempDir()
	if err := os.Chmod(tmp700, 0o700); err != nil {
		t.Fatalf("chmod: %v", err)
	}
	t.Setenv("TMPDIR", tmp700)
	t.Setenv("XDG_RUNTIME_DIR", tmp700)
	if got := currentCacheEnv().RuntimeDir(); got != "" {
		t.Errorf("hermetic default currentCacheEnv().RuntimeDir() = %q, want empty", got)
	}

	guard, _ := http.DefaultTransport.(*loopbackOnlyTransport)
	if guard != nil {
		_ = guard.takeRefused()
	}
	if resp, err := http.Post("https://pigweed-review.googlesource.com/", "text/plain", strings.NewReader("body")); err == nil || !strings.Contains(err.Error(), "refusing non-loopback") {
		if resp != nil {
			resp.Body.Close()
		}
		t.Errorf("non-loopback request error = %v, want refusal", err)
	}
	if guard != nil {
		if refused := guard.takeRefused(); len(refused) != 1 || refused[0] != "POST https://pigweed-review.googlesource.com/" {
			t.Errorf("guard.takeRefused() = %v, want [POST https://pigweed-review.googlesource.com/]", refused)
		}
	}

	srv := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.URL.Path == "/redirect-external" {
			http.Redirect(w, r, "https://example.com/leaked", http.StatusFound)
			return
		}
		io.WriteString(w, "ok")
	}))
	defer srv.Close()
	if resp, err := http.DefaultClient.Get(srv.URL + "/redirect-external"); err == nil || !strings.Contains(err.Error(), "refusing non-loopback") {
		if resp != nil {
			resp.Body.Close()
		}
		t.Errorf("redirect to external host error = %v, want refusal", err)
	}
	localhostURL := strings.Replace(srv.URL, "127.0.0.1", "localhost", 1)
	for _, targetURL := range []string{srv.URL, localhostURL} {
		resp, err := http.DefaultClient.Get(targetURL)
		if err != nil {
			t.Fatalf("loopback request to %s failed: %v", targetURL, err)
		}
		body, _ := io.ReadAll(resp.Body)
		resp.Body.Close()
		if string(body) != "ok" {
			t.Errorf("loopback response from %s = %q, want %q", targetURL, body, "ok")
		}
	}
}
