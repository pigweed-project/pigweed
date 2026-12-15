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

// This file enforces architectural, style, and safety invariants across the
// pw_ghish Go source tree using static AST inspection (go/parser and go/ast).
// It verifies that production files do not use legacy Go idioms (`interface{}`,
// `io/ioutil`), do not call `os.Exit` outside `cmd/main.go`, do not hardcode
// Fuchsia or Pigweed project policy outside `profile.go`, do not leak
// internal 1P partner names, and do not introduce new unannotated
// `if err != nil { return nil }` silent failure branches.

package pw_ghish

import (
	"fmt"
	"go/ast"
	"go/parser"
	"go/token"
	"path/filepath"
	"regexp"
	"slices"
	"strconv"
	"strings"
	"testing"

	"pigweed.dev/pw_ghish/internal/astcheck"
)

// TestInvariants_CobraCommandsUseRunE verifies that every cobra.Command composite
// literal in pw_ghish uses RunE / PreRunE / PersistentPreRunE / PostRunE /
// PersistentPostRunE and never the error-swallowing void fields.
func TestInvariants_CobraCommandsUseRunE(t *testing.T) {
	prohibitedFields := []string{"Run", "PreRun", "PersistentPreRun", "PostRun", "PersistentPostRun"}
	files := astcheck.MustLoadFiles(t, ".", "worktree", "cmd")
	// FindCompositeLits locates every cobra.Command{} struct literal; m.Field
	// inspects its key-value fields, and m.FuncName identifies the enclosing
	// function (replacing the bespoke isAliasCloneLiteral helper for root.go).
	for _, m := range astcheck.FindCompositeLits(files, "cobra.Command") {
		if filepath.Base(m.File.Path) == "root.go" && m.FuncName == "newRootAlias" {
			continue
		}
		for _, field := range prohibitedFields {
			if val, ok := m.Field(field); ok {
				t.Errorf("%s:%d: cobra.Command defines %s (at %s:%d); must use %sE returning error so failures are never silently ignored",
					m.File.Path, m.Line, field, m.File.Path, m.File.Line(val.Pos()), field)
			}
		}
	}
}

// TestInvariants_NoDirectExitOrStdoutPrint verifies that no non-main production
// file calls os.Exit / log.Fatal* or writes directly to stdout via fmt.Print*,
// fmt.Fprint*(os.Stdout, ...), os.Stdout.Write*, or built-in print/println
// (docs/sphinx/style/go.rst "CLI command architecture and state isolation").
func TestInvariants_NoDirectExitOrStdoutPrint(t *testing.T) {
	files := astcheck.MustLoadFiles(t, ".", "worktree")
	for _, cs := range astcheck.FindCalls(files, "os.Exit", "log.Fatal*", "fmt.Print*", "fmt.Fprint*") {
		if cs.Selector == "os.Exit" || strings.HasPrefix(cs.Selector, "log.Fatal") {
			t.Errorf("%s: %s called outside cmd/main.go; return an error instead", cs.Pos, cs.Selector)
			continue
		}
		if strings.HasPrefix(cs.Selector, "fmt.Fprint") {
			if len(cs.Call.Args) > 0 && cs.File.TextRange(cs.Call.Args[0].Pos(), cs.Call.Args[0].End()) == "os.Stdout" {
				t.Errorf("%s: direct call to %s(os.Stdout, ...) breaks hermetic test capture; use cmd.OutOrStdout()", cs.Pos, cs.Selector)
			}
			continue
		}
		t.Errorf("%s: direct call to %s writes to os.Stdout and breaks hermetic test capture; use fmt.F%s(cmd.OutOrStdout(), ...)",
			cs.Pos, cs.Selector, strings.ToLower(cs.Callee[:1])+cs.Callee[1:])
	}
	for _, fc := range files {
		for n := range ast.Preorder(fc.AST) {
			call, ok := n.(*ast.CallExpr)
			if !ok {
				continue
			}
			if id, ok := call.Fun.(*ast.Ident); ok && (id.Name == "print" || id.Name == "println") {
				t.Errorf("%s:%d: built-in %s called in production code; use cmd.OutOrStdout() or cmd.ErrOrStderr()", fc.Path, fc.Line(call.Pos()), id.Name)
			}
			if sel, ok := call.Fun.(*ast.SelectorExpr); ok && fc.TextRange(sel.X.Pos(), sel.X.End()) == "os.Stdout" {
				t.Errorf("%s:%d: direct call to os.Stdout.%s breaks hermetic test capture; use cmd.OutOrStdout()", fc.Path, fc.Line(call.Pos()), sel.Sel.Name)
			}
		}
	}
}

var gerritReviewEndpointRe = regexp.MustCompile(`(?:^|/)review(?:[/?#]|$)`)

func exprTargetsReviewEndpoint(e ast.Expr, localExprs map[string]ast.Expr, seen map[string]bool) bool {
	if e == nil {
		return false
	}
	switch x := e.(type) {
	case *ast.BasicLit:
		if x.Kind != token.STRING {
			return false
		}
		s, err := strconv.Unquote(x.Value)
		if err != nil {
			s = strings.Trim(x.Value, `"`+"`")
		}
		return strings.Contains(s, "/review") && gerritReviewEndpointRe.MatchString(s)
	case *ast.Ident:
		if seen[x.Name] {
			return false
		}
		next, ok := localExprs[x.Name]
		if !ok {
			return false
		}
		seen[x.Name] = true
		return exprTargetsReviewEndpoint(next, localExprs, seen)
	case *ast.BinaryExpr:
		return exprTargetsReviewEndpoint(x.X, localExprs, seen) ||
			exprTargetsReviewEndpoint(x.Y, localExprs, seen)
	case *ast.CallExpr:
		if id, ok := x.Fun.(*ast.Ident); ok && id.Name == "revisionEndpoint" && len(x.Args) >= 3 {
			if suffixTargetsReview(x.Args[2], localExprs, seen) {
				return true
			}
		}
		if sel, ok := x.Fun.(*ast.SelectorExpr); ok {
			if pkg, ok := sel.X.(*ast.Ident); ok && pkg.Name == "fmt" && sel.Sel.Name == "Sprintf" {
				for i, arg := range x.Args {
					if i == 0 {
						if exprTargetsReviewEndpoint(arg, localExprs, seen) {
							return true
						}
						continue
					}
					if suffixTargetsReview(arg, localExprs, seen) {
						return true
					}
				}
			}
		}
		for _, arg := range x.Args {
			if exprTargetsReviewEndpoint(arg, localExprs, seen) {
				return true
			}
		}
	}
	return false
}

func suffixTargetsReview(e ast.Expr, localExprs map[string]ast.Expr, seen map[string]bool) bool {
	switch x := e.(type) {
	case *ast.BasicLit:
		if x.Kind != token.STRING {
			return false
		}
		s, err := strconv.Unquote(x.Value)
		if err != nil {
			s = strings.Trim(x.Value, `"`+"`")
		}
		return gerritReviewEndpointRe.MatchString(s)
	case *ast.Ident:
		if seen[x.Name] {
			return false
		}
		next, ok := localExprs[x.Name]
		if !ok {
			return false
		}
		seen[x.Name] = true
		return suffixTargetsReview(next, localExprs, seen)
	}
	return exprTargetsReviewEndpoint(e, localExprs, seen)
}

func checkFuncBodyForDirectReviewCalls(t *testing.T, fc *astcheck.File, fn *ast.FuncDecl) {
	t.Helper()
	localExprs := make(map[string]ast.Expr)
	ast.Inspect(fn.Body, func(n ast.Node) bool {
		switch stmt := n.(type) {
		case *ast.AssignStmt:
			for i, lhs := range stmt.Lhs {
				if id, ok := lhs.(*ast.Ident); ok && i < len(stmt.Rhs) {
					localExprs[id.Name] = stmt.Rhs[i]
				}
			}
		case *ast.ValueSpec:
			for i, id := range stmt.Names {
				if i < len(stmt.Values) {
					localExprs[id.Name] = stmt.Values[i]
				}
			}
		}
		return true
	})

	ast.Inspect(fn.Body, func(n ast.Node) bool {
		call, ok := n.(*ast.CallExpr)
		if !ok {
			return true
		}
		sel, ok := call.Fun.(*ast.SelectorExpr)
		if !ok {
			return true
		}
		if (sel.Sel.Name == "do" || sel.Sel.Name == "doRaw") && len(call.Args) >= 3 {
			if exprTargetsReviewEndpoint(call.Args[2], localExprs, make(map[string]bool)) {
				t.Errorf("%s:%d: direct %s call to Gerrit /review endpoint in %s; use GerritClient.SetReview (via ChangeContext.SetReview) to preserve Drafts: \"KEEP\" and labels-unmarshal safety",
					fc.Path, fc.Line(call.Pos()), sel.Sel.Name, fn.Name.Name)
			}
		}
		return true
	})
}

// TestInvariants_SetReviewGoesThroughGerritClient verifies that no production
// code targets a Gerrit `/review` endpoint via `do` / `doRaw` outside
// `GerritClient.SetReview` in gerrit.go, preserving `Drafts: "KEEP"` and
// labels-unmarshal safety.
func TestInvariants_SetReviewGoesThroughGerritClient(t *testing.T) {
	for _, fc := range astcheck.MustLoadFiles(t, ".", "worktree", "cmd") {
		for _, decl := range fc.AST.Decls {
			fn, ok := decl.(*ast.FuncDecl)
			if !ok || fn.Body == nil {
				continue
			}
			if filepath.Base(fc.Path) == "gerrit.go" && fn.Name.Name == "SetReview" {
				continue
			}
			checkFuncBodyForDirectReviewCalls(t, fc, fn)
		}
	}
}

// TestInvariants_BoundedHTTPBodyReads verifies that every HTTP request/response
// body read uses readBoundedBody, readBoundedLog, or io.LimitReader rather than
// an unbounded io.ReadAll(resp.Body).
func TestInvariants_BoundedHTTPBodyReads(t *testing.T) {
	files := astcheck.MustLoadFiles(t, ".", "worktree", "cmd")
	for _, cs := range astcheck.FindCalls(files, "io.ReadAll", "ioutil.ReadAll") {
		if len(cs.Call.Args) != 1 {
			continue
		}
		if sel, ok := ast.Unparen(cs.Call.Args[0]).(*ast.SelectorExpr); ok && sel.Sel.Name == "Body" {
			t.Errorf("%s: unbounded %s(%s); use readBoundedBody, readBoundedLog, or io.LimitReader",
				cs.Pos, cs.Selector, cs.File.TextRange(cs.Call.Args[0].Pos(), cs.Call.Args[0].End()))
		}
	}
}

// TestInvariants_NoRawANSIEscapesOutsideUIGo verifies that no production Go
// file outside ui.go embeds raw ANSI CSI/OSC escape sequences (`\x1b[`, `\x1B[`,
// `\033[`, `\x1b]`, `\x1B]`), ensuring all terminal styling goes through
// ColorEnabled and PadRightStyled in ui.go (AGENTS.md invariant #15).
func TestInvariants_NoRawANSIEscapesOutsideUIGo(t *testing.T) {
	for _, fc := range astcheck.MustLoadFiles(t, ".", "worktree", "cmd") {
		if filepath.Base(fc.Path) == "ui.go" {
			continue
		}
		src := string(fc.Src)
		if strings.Contains(src, `\x1b[`) || strings.Contains(src, `\x1B[`) || strings.Contains(src, `\033[`) ||
			strings.Contains(src, `\x1b]`) || strings.Contains(src, `\x1B]`) {
			t.Errorf("%s: contains raw ANSI escape sequence outside ui.go; use Style* and PadRightStyled helpers in ui.go so NO_COLOR, non-TTY pipes, and coding agents receive pure plaintext (AGENTS.md invariant #15)", fc.Path)
		}
	}
}

// TestInvariants_NoLegacyGoIdioms verifies that production Go files use modern
// Go idioms ('any' instead of 'interface{}', and 'io'/'os' instead of 'io/ioutil')
// per docs/sphinx/style/go.rst ("Standard library generics and modern Go") and
// AGENTS.md invariant #13 ("Modern Go Style").
func TestInvariants_NoLegacyGoIdioms(t *testing.T) {
	for _, fc := range astcheck.MustLoadFiles(t, ".", "worktree", "cmd") {
		for _, imp := range fc.AST.Imports {
			if imp.Path.Value == `"io/ioutil"` {
				t.Errorf("%s:%d: deprecated io/ioutil import; use io or os (AGENTS.md invariant #13)", fc.Path, fc.Line(imp.Pos()))
			}
		}
		for n := range ast.Preorder(fc.AST) {
			if iface, ok := n.(*ast.InterfaceType); ok && iface.Methods != nil && len(iface.Methods.List) == 0 {
				t.Errorf("%s:%d: legacy interface{} type; use 'any' (AGENTS.md invariant #13)", fc.Path, fc.Line(iface.Pos()))
			}
		}
	}
}

type wrapsErrorRecorder struct {
	testing.TB
	errs []string
}

func (r *wrapsErrorRecorder) Helper() {}
func (r *wrapsErrorRecorder) Errorf(f string, a ...any) {
	r.errs = append(r.errs, fmt.Sprintf(f, a...))
}

// TestInvariants_DomainWrappers verifies that all //ghish:wraps domain wrappers
// are respected across pw_ghish, pw_ghish/worktree, and pw_ghish/cmd.
func TestInvariants_DomainWrappers(t *testing.T) {
	files := astcheck.MustLoadFiles(t, ".", "worktree", "cmd")
	astcheck.AssertWraps(t, files)

	for _, tc := range []struct {
		src, wantWrapper string
	}{
		{`package p; import "os/exec"; func f() { _ = exec.Command("git") }`, "ExecCommand"},
		{`package p; import "os/exec"; func f() { _, _ = exec.LookPath("git") }`, "LookPath"},
		{`package p; import "net/http"; func f() { _ = &http.Client{} }`, "EnsureSafeHTTPClient"},
		{`package p; import "net/http"; func f() { _ = &http.Transport{} }`, "EnsureSafeHTTPClient"},
		{`package p; import "net/http"; func f() { _ = http.DefaultClient }`, "EnsureSafeHTTPClient"},
		{`package p; import "net/http"; func f() { _, _ = http.Get("https://example.com") }`, "EnsureSafeHTTPClient"},
		{`package p; import "net/http"; func f() { _, _ = http.NewRequest("GET", "https://example.com", nil) }`, "EnsureSafeHTTPClient"},
		{`package p; import ("context"; "net/http"); func f(ctx context.Context) { _, _ = http.NewRequestWithContext(ctx, "GET", "https://example.com", nil) }`, "ExecuteWithAuthStrategy"},
		{`package pw_ghish; func f() { _ = &RealGitRunner{} }`, "NewGitClientInDir"},
		{`package worktree; import "pigweed.dev/pw_ghish"; func f() { _ = &pw_ghish.RealGitRunner{} }`, "NewGitClientInDir"},
		{`package p; import "os"; func f() { _ = os.RemoveAll("/tmp/x") }`, "SafeRemoveAll"},
		{`package p; import "os"; func f() { _, _ = os.UserConfigDir() }`, "ResolveUserConfigDir"},
	} {
		fset := token.NewFileSet()
		f, err := parser.ParseFile(fset, "bad.go", tc.src, 0)
		if err != nil {
			t.Fatalf("ParseFile(%s): %v", tc.src, err)
		}
		rec := &wrapsErrorRecorder{TB: t}
		astcheck.AssertWraps(rec, append(slices.Clone(files), &astcheck.File{AST: f, Path: "bad.go", Src: []byte(tc.src), Fset: fset}))
		if len(rec.errs) != 1 || !strings.Contains(rec.errs[0], "bypasses wrapper "+tc.wantWrapper) {
			t.Errorf("for %s: got %v, want 1 error mentioning wrapper %s", tc.src, rec.errs, tc.wantWrapper)
		}
	}
}

// findTestProcessSpawns reports direct process-spawning calls or references
// (exec.Command, exec.CommandContext, exec.Cmd literals, os.StartProcess,
// syscall.Exec, syscall.ForkExec, and ExecCommand / ExecCommandContext) in unit
// test file f.
func findTestProcessSpawns(fset *token.FileSet, f *ast.File) []string {
	banned := map[string][]string{
		"os/exec": {"Command", "CommandContext"},
		"os":      {"StartProcess"},
		"syscall": {"Exec", "ForkExec"},
	}
	pkgs := map[string]string{}
	var dotImports []string
	for _, imp := range f.Imports {
		ipath := strings.Trim(imp.Path.Value, `"`)
		if _, ok := banned[ipath]; !ok {
			continue
		}
		name := filepath.Base(ipath)
		if imp.Name != nil {
			name = imp.Name.Name
		}
		if name == "." {
			dotImports = append(dotImports, ipath)
			continue
		}
		pkgs[name] = ipath
	}
	isExecCmdType := func(e ast.Expr) bool {
		switch typ := e.(type) {
		case *ast.SelectorExpr:
			id, ok := typ.X.(*ast.Ident)
			return ok && pkgs[id.Name] == "os/exec" && typ.Sel.Name == "Cmd"
		case *ast.Ident:
			return typ.Name == "Cmd" && slices.Contains(dotImports, "os/exec")
		}
		return false
	}
	var found []string
	ast.Inspect(f, func(n ast.Node) bool {
		switch x := n.(type) {
		case *ast.SelectorExpr:
			if x.Sel.Name == "ExecCommand" || x.Sel.Name == "ExecCommandContext" {
				found = append(found, fset.Position(x.Pos()).String()+": "+x.Sel.Name)
				return true
			}
			id, ok := x.X.(*ast.Ident)
			if !ok {
				return true
			}
			if ipath, ok := pkgs[id.Name]; ok && slices.Contains(banned[ipath], x.Sel.Name) {
				found = append(found, fset.Position(x.Pos()).String()+": "+id.Name+"."+x.Sel.Name)
			}
		case *ast.CompositeLit:
			if isExecCmdType(x.Type) {
				found = append(found, fset.Position(x.Pos()).String()+": exec.Cmd literal")
			}
		case *ast.CallExpr:
			id, ok := x.Fun.(*ast.Ident)
			if !ok {
				return true
			}
			if id.Name == "ExecCommand" || id.Name == "ExecCommandContext" {
				found = append(found, fset.Position(x.Pos()).String()+": "+id.Name)
				return true
			}
			for _, ipath := range dotImports {
				if slices.Contains(banned[ipath], id.Name) {
					found = append(found, fset.Position(x.Pos()).String()+": dot-imported "+ipath+"."+id.Name)
				}
			}
		}
		return true
	})
	return found
}

// TestInvariants_UnitTestsUseGitFixtures verifies that unit test files never
// spawn subprocesses directly (via exec.Command / ExecCommandContext) outside
// brokenpipe_test.go and workspace_hook_test.go, and that every Test* function
// using RealGitRunner, NewGitClientInDir, NewExecGitRunner, or runTestGit
// guards execution via a LookPath("git") fixture.
func TestInvariants_UnitTestsUseGitFixtures(t *testing.T) {
	directSpawnAllowlist := []string{"brokenpipe_test.go", "workspace_hook_test.go"}
	for _, fc := range astcheck.MustLoadTestFiles(t, ".", "worktree") {
		base := filepath.Base(fc.Path)
		if base == "live_test.go" {
			continue
		}
		for _, v := range findTestGitViolations(fc.Fset, fc.AST, slices.Contains(directSpawnAllowlist, base)) {
			t.Errorf("%s", v)
		}
	}
	fset := token.NewFileSet()

	for _, tc := range []struct {
		name string
		src  string
	}{
		{"direct ExecCommandContext in test", `package p; import "testing"; func TestX(t *testing.T) { _ = ExecCommandContext(t.Context(), "git", "init") }`},
		{"unguarded RealGitRunner in test", `package p; import "testing"; func TestX(t *testing.T) { r := &RealGitRunner{}; _ = r }`},
	} {
		f, err := parser.ParseFile(fset, tc.name+".go", tc.src, 0)
		if err != nil {
			t.Fatalf("ParseFile(%s): %v", tc.name, err)
		}
		if got := findTestGitViolations(fset, f, false); len(got) == 0 {
			t.Errorf("%s: expected AST violation, got none", tc.name)
		}
	}
}

func findTestGitViolations(fset *token.FileSet, f *ast.File, allowDirectSpawn bool) []string {
	realGitSymbols := []string{"RealGitRunner", "NewGitClientInDir", "NewExecGitRunner", "runTestGit"}
	gitFixtureGuards := []string{"initTestRepo", "initTestRepoWithOrigin", "newTestGitRepo", "NewKindSmokeFixture", "setupPerfBudgetPool", "LookPath"}
	var violations []string
	if !allowDirectSpawn {
		violations = append(violations, findTestProcessSpawns(fset, f)...)
	}
	for _, decl := range f.Decls {
		fn, ok := decl.(*ast.FuncDecl)
		if !ok || fn.Body == nil || !strings.HasPrefix(fn.Name.Name, "Test") {
			continue
		}
		var realGitPos token.Pos
		var hasGuard bool
		ast.Inspect(fn.Body, func(n ast.Node) bool {
			id, ok := n.(*ast.Ident)
			if !ok {
				return true
			}
			if realGitPos == token.NoPos && slices.Contains(realGitSymbols, id.Name) {
				realGitPos = id.Pos()
			}
			if slices.Contains(gitFixtureGuards, id.Name) {
				hasGuard = true
			}
			return true
		})
		if realGitPos != token.NoPos && !hasGuard {
			violations = append(violations, fset.Position(realGitPos).String()+": "+fn.Name.Name+" uses real git without calling initTestRepo, newTestGitRepo, or exec.LookPath(\"git\")")
		}
	}
	return violations
}

var (
	legacyEnvPrefixRe = regexp.MustCompile(`^(?:GH_ISH|_?PW_GH)`)
	legacyNamingRe    = regexp.MustCompile(`(?i)\bgh-ish\b|\bpw-ghish\b|\bgerrit-cli\b|GH_ISH_|\b_?PW_GH_|\.config/pw_ghish|\.cache/pw_ghish|(?:XDG_(?:CONFIG_HOME|CACHE_HOME|RUNTIME_DIR)|TMPDIR|Caches|<runtime_base>)/pw_ghish|pigweed/gh/cipd`)
)

// legacyShimMarker matches the rollout-shim annotation used to exempt
// backward-compatibility shims tracked by b/586589869.
// todo-check: ignore
const legacyShimMarker = "TODO: b/586589869"

// legacyShimExempt reports whether line (1-based) in lines carries, or is
// immediately preceded by, a rollout-shim annotation for b/586589869.
//
// TODO: b/586589869 - Remove this exemption once rollout shims are deleted.
func legacyShimExempt(lines []string, line int) bool {
	if line < 1 || line > len(lines) {
		return false
	}
	if strings.Contains(lines[line-1], legacyShimMarker) {
		return true
	}
	for i := line - 2; i >= 0 && i >= line-15; i-- {
		trimmed := strings.TrimSpace(lines[i])
		if strings.Contains(trimmed, legacyShimMarker) {
			return true
		}
		// Stop walking back past a blank line or block boundary.
		if trimmed == "" || trimmed == "}" {
			break
		}
	}
	return false
}

func findLegacyNamingViolations(files []*astcheck.File) []string {
	var violations []string
	for _, cs := range astcheck.FindCalls(files, "os.Getenv", "os.LookupEnv", "os.Setenv") {
		key, ok := astcheck.StringLitArg(cs.Call, 0)
		if ok && legacyEnvPrefixRe.MatchString(key) {
			lines := strings.Split(string(cs.File.Src), "\n")
			if !legacyShimExempt(lines, cs.File.Line(cs.Call.Pos())) {
				violations = append(violations, fmt.Sprintf("%s: %s(%q) uses legacy env prefix; use GHISH_* / _GHISH_* (and Getenv for soft-transition fallbacks)", cs.Pos, cs.Selector, key))
			}
		}
	}
	for _, cs := range astcheck.FindCalls(files, "filepath.Join") {
		lines := strings.Split(string(cs.File.Src), "\n")
		if legacyShimExempt(lines, cs.File.Line(cs.Call.Pos())) {
			continue
		}
		for i := range len(cs.Call.Args) {
			if seg, ok := astcheck.StringLitArg(cs.Call, i); ok && seg == "pw_ghish" {
				violations = append(violations, fmt.Sprintf("%s: filepath.Join uses legacy dir segment %q; use \"ghish\"", cs.Pos, seg))
			}
		}
	}
	for _, fc := range files {
		lines := strings.Split(string(fc.Src), "\n")
		for n := range ast.Preorder(fc.AST) {
			lit, ok := n.(*ast.BasicLit)
			if !ok || lit.Kind != token.STRING {
				continue
			}
			val, err := strconv.Unquote(lit.Value)
			if err != nil {
				val = strings.Trim(lit.Value, `"`+"`")
			}
			if m := legacyNamingRe.FindString(val); m != "" && !legacyShimExempt(lines, fc.Line(lit.Pos())) {
				violations = append(violations, fmt.Sprintf("%s:%d: string literal contains legacy name %q; use canonical ghish / GHISH_* naming", fc.Path, fc.Line(lit.Pos()), m))
			}
		}
		for _, cg := range fc.AST.Comments {
			for _, c := range cg.List {
				if m := legacyNamingRe.FindString(c.Text); m != "" && !legacyShimExempt(lines, fc.Line(c.Pos())) {
					violations = append(violations, fmt.Sprintf("%s:%d: comment contains legacy name %q; use canonical ghish / GHISH_* naming", fc.Path, fc.Line(c.Pos()), m))
				}
			}
		}
	}
	return violations
}

// TestInvariants_ConsistentNaming verifies that production Go code uses
// canonical `ghish` / `GHISH_*` / `_GHISH_*` naming and XDG paths rather than
// reintroducing legacy `gh-ish`, `GH_ISH_*`, `PW_GH_*`, `pw-ghish`, or
// `gerrit-cli` spellings (except explicit b/586589869 rollout shims).
func TestInvariants_ConsistentNaming(t *testing.T) {
	files := astcheck.MustLoadFiles(t, ".", "worktree", "cmd")
	for _, v := range findLegacyNamingViolations(files) {
		t.Error(v)
	}
	for _, tc := range []struct {
		name      string
		src       string
		wantCount int
	}{
		{"legacy os.Getenv rejected", `package p; import "os"; func f() { _ = os.Getenv("GH_ISH_AUTH_MODE") }`, 2},
		{"legacy string literal rejected", `package p; const s = "via gh-ish"`, 1},
		{"legacy comment rejected", "package p\n// Use PW_GH_BIN here.\n", 1},
		{"legacy runtime_base comment rejected", "package p\n// Returns <runtime_base>/pw_ghish.\n", 1},
		{"legacy filepath.Join segment rejected", `package p; import "path/filepath"; func f() { _ = filepath.Join("/home", ".config", "pw_ghish") }`, 1},
		{"rollout shim exempted", "package p\n// TODO: b/586589869 - legacy shim.\nconst s = \"gh-ish\"\n", 0},
	} {
		fset := token.NewFileSet()
		f, err := parser.ParseFile(fset, tc.name+".go", tc.src, parser.ParseComments)
		if err != nil {
			t.Fatalf("ParseFile(%s): %v", tc.name, err)
		}
		got := findLegacyNamingViolations([]*astcheck.File{{AST: f, Path: tc.name + ".go", Src: []byte(tc.src), Fset: fset}})
		if len(got) != tc.wantCount {
			t.Errorf("%s: got %d violations (%v), want %d", tc.name, len(got), got, tc.wantCount)
		}
	}
}

// allowedEnvVars is the closed set of environment variables production Go code
// in pw_ghish may read. Callers keep using plain os.Getenv / os.LookupEnv while
// this allowlist prevents drive-by env knobs (both GHISH_* and unprefixed names)
// from creeping back in.
var allowedEnvVars = map[string]bool{
	// Custom ghish IPC / debug switches.
	"GHISH_ACTIVE":         true,
	"GHISH_ALLOW_RAW_PUSH": true,
	"GHISH_INVOKED_AS":     true,
	"GHISH_CACHE":          true,
	// Superseded by pure-TOML user config in a follow-up commit.
	"GHISH_AUTH_MODE":   true,
	"GHISH_ONCALL_FILE": true,
	"GHISH_IDE_SYNC":    true,
	// Standard OS, XDG, terminal, and toolchain variables.
	"XDG_CONFIG_HOME":             true,
	"XDG_CACHE_HOME":              true,
	"XDG_RUNTIME_DIR":             true,
	"TMPDIR":                      true,
	"PWD":                         true,
	"USER":                        true,
	"BROWSER":                     true,
	"NO_COLOR":                    true,
	"TERM":                        true,
	"BUILD_WORKING_DIRECTORY":     true,
	"BUILD_WORKSPACE_DIRECTORY":   true,
	"PW_ENVIRONMENT_ROOT":         true,
	"LUCI_AUTH_CREDENTIAL_HELPER": true,
	"GOOGLE_CLOUD_QUOTA_PROJECT":  true,
	"CONVERSATION_ID":             true,
	// Standard coding-agent harness markers (read via agentEnvVars).
	"AI_AGENT":          true,
	"ANTIGRAVITY_AGENT": true,
	"GEMINI_CLI":        true,
	"CLAUDECODE":        true,
	"CURSOR_AGENT":      true,
	"CODEX_SANDBOX":     true,
}

func enclosingFuncName(f *ast.File, pos token.Pos) string {
	for _, decl := range f.Decls {
		if fn, ok := decl.(*ast.FuncDecl); ok && fn.Pos() <= pos && pos <= fn.End() {
			return fn.Name.Name
		}
	}
	return ""
}

func findDisallowedEnvReads(files []*astcheck.File) (violations []string, seen map[string]bool) {
	seen = make(map[string]bool)
	for _, cs := range astcheck.FindCalls(files, "os.Getenv", "os.LookupEnv", "syscall.Getenv", "Getenv", "GetenvWithName") {
		if filepath.Base(cs.File.Path) == "environment.go" {
			switch enclosingFuncName(cs.File.AST, cs.Call.Pos()) {
			case "Getenv", "GetenvWithName", "IsAgentEnv":
				continue
			}
		}
		key, ok := astcheck.StringLitArg(cs.Call, 0)
		if !ok {
			violations = append(violations, fmt.Sprintf("%s: %s must take a string literal key in allowedEnvVars", cs.Pos, cs.Selector))
			continue
		}
		if !allowedEnvVars[key] {
			violations = append(violations, fmt.Sprintf("%s: %s(%q) is not in allowedEnvVars (pw_ghish/invariants_ast_test.go)", cs.Pos, cs.Selector, key))
			continue
		}
		seen[key] = true
	}
	return violations, seen
}

// TestInvariants_AllowedEnvVars verifies that every production environment read
// uses a declared literal in allowedEnvVars and that no stale entries linger.
func TestInvariants_AllowedEnvVars(t *testing.T) {
	files := astcheck.MustLoadFiles(t, ".", "worktree", "cmd")
	violations, seen := findDisallowedEnvReads(files)
	for _, v := range violations {
		t.Error(v)
	}
	for _, k := range agentEnvVars {
		if !allowedEnvVars[k] {
			t.Errorf("agentEnvVars contains undeclared key %q", k)
		}
		seen[k] = true
	}
	for k := range allowedEnvVars {
		if !seen[k] {
			t.Errorf("allowedEnvVars entry %q has no production reader; remove it", k)
		}
	}
	for _, tc := range []struct {
		name, src string
	}{
		{"undeclared var", `package p; import "os"; func f() { _ = os.Getenv("LUCI_TOKEN") }`},
		{"dynamic key", `package p; import "os"; func f(k string) { _ = os.Getenv(k) }`},
	} {
		fset := token.NewFileSet()
		f, err := parser.ParseFile(fset, "bad.go", tc.src, 0)
		if err != nil {
			t.Fatalf("ParseFile(%s): %v", tc.name, err)
		}
		if got, _ := findDisallowedEnvReads([]*astcheck.File{{AST: f, Path: "bad.go", Src: []byte(tc.src), Fset: fset}}); len(got) != 1 {
			t.Errorf("%s: got %v, want 1 violation", tc.name, got)
		}
	}
}
