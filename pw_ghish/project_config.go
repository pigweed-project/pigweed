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
	"cmp"
	"context"
	"errors"
	"fmt"
	"maps"
	"net/url"
	"os"
	"path/filepath"
	"reflect"
	"slices"
	"strings"
	"sync"

	"github.com/BurntSushi/toml"
	"github.com/spf13/cobra"
)

const (
	defaultIssueHost        = "issuetracker.google.com"
	defaultBugTrailerFormat = "Bug: b/{id}"
)

type configScope string

const (
	scopeRepo configScope = "repo"
	scopeUser configScope = "user"
	scopeBoth configScope = "both"
)

// ProjectConfig is the canonical declarative configuration for ghish.
//
// Configuration loads from two fixed TOML files, merged over DefaultProjectConfig:
//  1. User preferences: ~/.config/ghish/config.toml (user-scoped and "both" keys)
//  2. Repository policy: <repo-root>/.ghish.toml (repo-scoped and "both" keys)
//
// Every TOML field carries a scope tag of "user", "repo", or "both".
// User config rejects "repo" keys so personal settings cannot hijack Git
// auto-detection in other repositories; checked-in .ghish.toml rejects "user"
// keys.
type ProjectConfig struct {
	Auth     AuthSettings     `toml:"auth"`
	Gerrit   GerritSettings   `toml:"gerrit"`
	CI       CISettings       `toml:"ci"`
	Issue    IssueSettings    `toml:"issue"`
	Worktree WorktreeSettings `toml:"worktree"`

	// Warnings holds non-fatal load diagnostics (such as unknown TOML keys).
	Warnings []string `toml:"-"`
}

type AuthSettings struct {
	Mode AuthMode `toml:"mode" scope:"user"`
}

type GerritSettings struct {
	Host            string            `toml:"host" scope:"repo"`
	Project         string            `toml:"project" scope:"repo"`
	Remote          string            `toml:"remote" scope:"repo"`
	DefaultBranch   string            `toml:"default_branch" scope:"repo"`
	Shortlinks      map[string]string `toml:"shortlinks" scope:"both"`
	SubmodulePolicy string            `toml:"submodule_policy" scope:"repo"`
	ForbidTopics    bool              `toml:"forbid_topics" scope:"repo"`
}

type CISettings struct {
	BuildbucketProject string   `toml:"buildbucket_project" scope:"repo"`
	Providers          []string `toml:"providers" scope:"repo"`
	HideTagFilters     []string `toml:"hide_tag_filters" scope:"repo"`
	LocalPresubmitHint string   `toml:"local_presubmit_hint" scope:"repo"`
}

type IssueSettings struct {
	Host             string `toml:"host" scope:"repo"`
	DefaultComponent int64  `toml:"default_component" scope:"repo"`
	TrailerFormat    string `toml:"trailer_format" scope:"repo"`
}

type WorktreeSettings struct {
	Enabled      bool   `toml:"enabled" scope:"repo"`
	DisabledHint string `toml:"disabled_hint" scope:"repo"`
	SlotPrefix   string `toml:"slot_prefix" scope:"repo"`
	IDESync      bool   `toml:"ide_sync" scope:"user"`
}

// DefaultProjectConfig returns canonical defaults with initialized maps.
func DefaultProjectConfig() *ProjectConfig {
	return &ProjectConfig{
		Auth:   AuthSettings{Mode: AuthModeAuto},
		Gerrit: GerritSettings{Shortlinks: make(map[string]string), SubmodulePolicy: "allow"},
		CI: CISettings{
			Providers:      []string{"auto"},
			HideTagFilters: []string{"hide-in-gerrit:subbuild"},
		},
		Issue:    IssueSettings{Host: defaultIssueHost, TrailerFormat: defaultBugTrailerFormat},
		Worktree: WorktreeSettings{Enabled: true, IDESync: true},
	}
}

// FindGitTopLevelOnDisk walks upward from startDir to find the nearest ancestor
// containing a .git directory or file, returning startDir if none is found.
func FindGitTopLevelOnDisk(startDir string) string {
	return findGitTopLevelOnDisk(startDir)
}

func findGitTopLevelOnDisk(startDir string) string {
	curr := startDir
	for {
		if _, err := os.Stat(filepath.Join(curr, ".git")); err == nil {
			return curr
		}
		parent := filepath.Dir(curr)
		if parent == curr {
			return startDir
		}
		curr = parent
	}
}

// IssueBaseURL returns the web base URL for the configured issue tracker host.
func (c *ProjectConfig) IssueBaseURL() string {
	return "https://" + c.Issue.Host
}

func (c *ProjectConfig) IssueWebURL(issueID int64) string {
	return fmt.Sprintf("%s/issues/%d", c.IssueBaseURL(), issueID)
}

// ShortlinkForHost returns the preferred shortlink prefix (with trailing "/")
// for gerritHost from configured shortlinks, falling back to built-in shortlinks.
func (c *ProjectConfig) ShortlinkForHost(gerritHost string) string {
	targetHost := CanonicalGerritHost(gerritHost)
	if targetHost == "" {
		return ""
	}
	for _, prefix := range slices.Sorted(maps.Keys(c.Gerrit.Shortlinks)) {
		if c.Gerrit.Shortlinks[prefix] == targetHost {
			return prefix
		}
	}
	return defaultGerritShortlinks[targetHost]
}

func normalizeIssueHost(raw string) (string, error) {
	trimmed := strings.TrimSpace(raw)
	if trimmed == "" {
		return defaultIssueHost, nil
	}
	toParse := trimmed
	if !strings.Contains(toParse, "://") {
		toParse = "https://" + toParse
	}
	parsed, err := url.Parse(toParse)
	if err != nil || parsed.Host == "" || (parsed.Scheme != "http" && parsed.Scheme != "https") ||
		(parsed.Path != "" && parsed.Path != "/") || parsed.RawQuery != "" || parsed.Fragment != "" {
		return "", fmt.Errorf("invalid issue.host %q: expected a hostname (e.g. %q)", raw, defaultIssueHost)
	}
	return strings.ToLower(parsed.Host), nil
}

func normalizeShortlink(rawPrefix, rawHost string) (string, string, error) {
	prefix := strings.TrimRight(strings.TrimSpace(rawPrefix), "/")
	if prefix == "" {
		return "", "", fmt.Errorf("invalid gerrit.shortlinks entry %q: prefix must not be empty", rawPrefix)
	}
	host := CanonicalGerritHost(rawHost)
	if host == "" {
		return "", "", fmt.Errorf("invalid gerrit.shortlinks[%q] %q: host must not be empty", rawPrefix, rawHost)
	}
	return prefix + "/", host, nil
}

// Validate normalizes string fields, defaults, and shortlinks in place and
// checks typed invariants. Auth.Mode is normalized here and validated by
// ResolveAuthMode so CLI --auth-mode can override an invalid auth.mode in TOML.
func (c *ProjectConfig) Validate() error {
	c.Auth.Mode = AuthMode(strings.ToLower(strings.TrimSpace(string(c.Auth.Mode))))
	if c.Auth.Mode == "" {
		c.Auth.Mode = AuthModeAuto
	}
	c.Gerrit.Host = strings.TrimSpace(c.Gerrit.Host)
	c.Gerrit.Project = strings.Trim(strings.TrimSpace(c.Gerrit.Project), "/")
	c.Gerrit.Remote = strings.TrimSpace(c.Gerrit.Remote)
	c.Gerrit.DefaultBranch = strings.TrimSpace(c.Gerrit.DefaultBranch)
	if c.Gerrit.Remote != "" && !isValidRemoteName(c.Gerrit.Remote) {
		return fmt.Errorf("invalid gerrit.remote %q: must be a git remote name", c.Gerrit.Remote)
	}
	normalized := make(map[string]string, len(c.Gerrit.Shortlinks))
	for rawPrefix, rawHost := range c.Gerrit.Shortlinks {
		prefix, host, err := normalizeShortlink(rawPrefix, rawHost)
		if err != nil {
			return err
		}
		normalized[prefix] = host
	}
	c.Gerrit.Shortlinks = normalized
	c.Gerrit.SubmodulePolicy = strings.ToLower(strings.TrimSpace(c.Gerrit.SubmodulePolicy))
	if c.Gerrit.SubmodulePolicy == "" {
		c.Gerrit.SubmodulePolicy = "allow"
	}
	switch c.Gerrit.SubmodulePolicy {
	case "allow", "warn-unpushed", "require-pushed", "forbid-manual-rolls":
	default:
		return fmt.Errorf("invalid gerrit.submodule_policy %q", c.Gerrit.SubmodulePolicy)
	}
	c.CI.BuildbucketProject = strings.TrimSpace(c.CI.BuildbucketProject)
	c.CI.LocalPresubmitHint = strings.TrimSpace(c.CI.LocalPresubmitHint)
	for i, p := range c.CI.Providers {
		norm := strings.ToLower(strings.TrimSpace(p))
		switch norm {
		case "auto", "buildbucket", "busytown":
			c.CI.Providers[i] = norm
		default:
			return fmt.Errorf("invalid ci.providers entry %q: must be auto, buildbucket, or busytown", p)
		}
	}
	issueHost, err := normalizeIssueHost(c.Issue.Host)
	if err != nil {
		return err
	}
	c.Issue.Host = issueHost
	c.Issue.TrailerFormat = strings.TrimSpace(c.Issue.TrailerFormat)
	if c.Issue.TrailerFormat == "" {
		c.Issue.TrailerFormat = defaultBugTrailerFormat
	}
	c.Worktree.SlotPrefix = strings.TrimSpace(c.Worktree.SlotPrefix)
	c.Worktree.DisabledHint = strings.TrimSpace(c.Worktree.DisabledHint)
	if c.Issue.DefaultComponent < 0 {
		return fmt.Errorf("invalid issue.default_component %d: must be non-negative", c.Issue.DefaultComponent)
	}
	return nil
}

var settingScopeByKey = buildSettingScopes()

// buildSettingScopes reflects over ProjectConfig's `toml` and `scope` struct
// tags once at init to build a "section.key" -> configScope lookup table, so
// applyTOMLFile can enforce user vs. repo scope boundaries without maintaining
// a separate hardcoded map that could drift from the struct.
func buildSettingScopes() map[string]configScope {
	scopes := make(map[string]configScope)
	configType := reflect.TypeFor[ProjectConfig]()
	for i := range configType.NumField() {
		section := configType.Field(i)
		sectionTag, _, _ := strings.Cut(section.Tag.Get("toml"), ",")
		if sectionTag == "" || sectionTag == "-" || section.Type.Kind() != reflect.Struct {
			continue
		}
		for j := range section.Type.NumField() {
			field := section.Type.Field(j)
			fieldTag, _, _ := strings.Cut(field.Tag.Get("toml"), ",")
			if fieldTag == "" || fieldTag == "-" {
				continue
			}
			scopes[sectionTag+"."+fieldTag] = configScope(field.Tag.Get("scope"))
		}
	}
	return scopes
}

func userConfigPath() string {
	if dir := ResolveUserConfigDir("", false); dir != "" {
		return filepath.Join(dir, "config.toml")
	}
	return ""
}

// LoadConfig loads, merges, normalizes, and validates the two-file pure-TOML
// configuration stack: user (~/.config/ghish/config.toml) and repository
// (<repo-root>/.ghish.toml discovered by walking up from cwd to .git).
// Passing an empty cwd loads only the user config (skipping repository lookup).
func LoadConfig(cwd string) (*ProjectConfig, error) {
	dst := DefaultProjectConfig()
	loadFile := func(path string, fileScope configScope) error {
		data, err := os.ReadFile(path)
		if err != nil {
			if errors.Is(err, os.ErrNotExist) {
				return nil
			}
			return fmt.Errorf("failed to read %s: %w", path, err)
		}
		if err := applyTOMLFile(path, string(data), fileScope, dst); err != nil {
			return err
		}
		if err := dst.Validate(); err != nil {
			return fmt.Errorf("%s: %w", path, err)
		}
		return nil
	}
	if path := userConfigPath(); path != "" {
		if err := loadFile(path, scopeUser); err != nil {
			return nil, err
		}
	}
	if cwd != "" {
		if abs, err := filepath.Abs(cwd); err == nil {
			cwd = abs
		}
		repoRoot := findGitTopLevelOnDisk(cwd)
		if err := loadFile(filepath.Join(repoRoot, ".ghish.toml"), scopeRepo); err != nil {
			return nil, err
		}
	}
	return dst, nil
}

func applyTOMLFile(filePath, content string, fileScope configScope, dst *ProjectConfig) error {
	// Decode newly defined shortlinks separately so normalizing keys (adding a
	// trailing "/") lets repo entries deterministically override user entries
	// even if one includes "/" and the other omits it.
	prevShortlinks := dst.Gerrit.Shortlinks
	dst.Gerrit.Shortlinks = nil

	md, err := toml.Decode(content, dst)
	if err != nil {
		var pe toml.ParseError
		if errors.As(err, &pe) && pe.Position.Line > 0 {
			return fmt.Errorf("%s:%d: %w", filePath, pe.Position.Line, err)
		}
		return fmt.Errorf("%s: %w", filePath, err)
	}
	newShortlinks := dst.Gerrit.Shortlinks
	dst.Gerrit.Shortlinks = prevShortlinks
	for rawPrefix, rawHost := range newShortlinks {
		prefix, host, normErr := normalizeShortlink(rawPrefix, rawHost)
		if normErr != nil {
			return fmt.Errorf("%s: %w", filePath, normErr)
		}
		dst.Gerrit.Shortlinks[prefix] = host
	}
	for _, unknownKey := range md.Undecoded() {
		dst.Warnings = append(dst.Warnings, fmt.Sprintf("%s: ignoring unknown config key %q", filePath, unknownKey.String()))
	}
	for _, tomlKey := range md.Keys() {
		// md.Keys() includes top-level section headers like [gerrit] (len 1);
		// only "section.field" settings (len 2) and map entries (len 3) carry a scope.
		if len(tomlKey) < 2 {
			continue
		}
		// BurntSushi/toml decodes struct fields case-insensitively and emits
		// 3-segment keys for map tables (e.g. ["gerrit", "shortlinks", "pwrev"]),
		// so lowercase the first two segments to match settingScopeByKey.
		key := strings.ToLower(tomlKey[0] + "." + tomlKey[1])
		switch settingScopeByKey[key] {
		case scopeUser:
			if fileScope == scopeRepo {
				return fmt.Errorf("%s: key %q is user-scoped and cannot be set in .ghish.toml (move it to ~/.config/ghish/config.toml)", filePath, key)
			}
		case scopeRepo:
			if fileScope == scopeUser {
				return fmt.Errorf("%s: key %q is repo-scoped and cannot be set in %s (set it in <repo-root>/.ghish.toml)", filePath, key, filepath.Base(filePath))
			}
		}
	}
	return nil
}

func LoadCommandProjectConfig(cmd *cobra.Command) (*ProjectConfig, error) {
	if cmd == nil {
		return DefaultProjectConfig(), nil
	}
	cfg := GetConfig(cmd)
	if cfg == nil {
		cfg = &Config{}
	}
	cfg.setDefaultErrWriter(cmd.ErrOrStderr())
	return cfg.LoadProjectConfig(cmd.Context())
}

// CheckWorktreeEnabled returns an actionable error if worktree commands are
// disabled in this repository's configuration.
func CheckWorktreeEnabled(cmd *cobra.Command) error {
	cfg := GetConfig(cmd)
	if cfg == nil {
		return nil
	}
	cfg.setDefaultErrWriter(cmd.ErrOrStderr())
	pcfg, err := cfg.LoadProjectConfig(cmd.Context())
	if err != nil {
		return err
	}
	if pcfg.Worktree.Enabled {
		return nil
	}
	msg := "worktree commands ('gh wt' / 'gh worktree' / 'gh issue develop --worktree') are disabled for this repository.\n\n" +
		"Why: '[worktree] enabled = false' is configured in .ghish.toml."
	if pcfg.Worktree.DisabledHint != "" {
		msg += "\n\nAlternative:\n  " + pcfg.Worktree.DisabledHint
	}
	return errors.New(msg)
}

func ResolveBugTrailerFormat(ctx context.Context, cfg *Config) (string, error) {
	pcfg, err := cfg.LoadProjectConfig(ctx)
	if err != nil {
		return "", err
	}
	return pcfg.Issue.TrailerFormat, nil
}

var (
	customShortlinksMu sync.RWMutex
	customShortlinks   []gerritShortlink
)

// SetCustomShortlinks replaces the active custom shortlink mappings used by ParseChangeTarget.
func SetCustomShortlinks(shortlinks map[string]string) {
	customShortlinksMu.Lock()
	defer customShortlinksMu.Unlock()
	if len(shortlinks) == 0 {
		customShortlinks = nil
		return
	}
	list := make([]gerritShortlink, 0, len(shortlinks))
	for rawPrefix, rawHost := range shortlinks {
		prefix, host, err := normalizeShortlink(rawPrefix, rawHost)
		if err != nil {
			continue
		}
		list = append(list, gerritShortlink{prefix: prefix, host: host})
	}
	// Sort longest prefix first so more specific prefixes (e.g. "acmer/i/") match before shorter ones ("acmer/").
	slices.SortFunc(list, func(a, b gerritShortlink) int {
		if c := cmp.Compare(len(b.prefix), len(a.prefix)); c != 0 {
			return c
		}
		return cmp.Compare(a.prefix, b.prefix)
	})
	customShortlinks = list
}

func getCustomShortlinks() []gerritShortlink {
	customShortlinksMu.RLock()
	defer customShortlinksMu.RUnlock()
	return slices.Clone(customShortlinks)
}
