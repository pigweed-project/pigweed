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
	"cmp"
	"context"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"sync"

	"github.com/BurntSushi/toml"
	"github.com/spf13/cobra"
)

// ProjectConfig represents the merged declarative configuration from `.ghish.toml`
// files (from the repository root down to the working directory) and `git config`
// (`ghish.*`) overrides.
type ProjectConfig struct {
	Gerrit       GerritProjectConfig   `json:"gerrit"`
	CI           CIProjectConfig       `json:"ci"`
	Issue        IssueProjectConfig    `json:"issue"`
	Worktree     WorktreeProjectConfig `json:"worktree"`
	Oncall       OncallProjectConfig   `json:"oncall"`
	AuthMode     string                `json:"auth_mode,omitempty"`
	BlockRawPush bool                  `json:"block_raw_push,omitempty"`
}

// GerritProjectConfig holds `[gerrit]` configuration settings.
type GerritProjectConfig struct {
	Host            string            `json:"host,omitempty"`
	Project         string            `json:"project,omitempty"`
	Remote          string            `json:"remote,omitempty"`
	DefaultBranch   string            `json:"default_branch,omitempty"`
	Shortlinks      map[string]string `json:"shortlinks,omitempty"`
	SubmodulePolicy string            `json:"submodule_policy,omitempty"`
	ForbidTopics    bool              `json:"forbid_topics,omitempty"`
}

// CIProjectConfig holds `[ci]` configuration settings.
type CIProjectConfig struct {
	BuildbucketProject string   `json:"buildbucket_project,omitempty"`
	Providers          []string `json:"providers,omitempty"`
	HideTagFilters     []string `json:"hide_tag_filters,omitempty"`
	LocalPresubmitHint string   `json:"local_presubmit_hint,omitempty"`
}

// IssueProjectConfig holds `[issue]` configuration settings.
type IssueProjectConfig struct {
	Host             string `json:"host,omitempty"`
	DefaultComponent int64  `json:"default_component,omitempty"`
	TrailerFormat    string `json:"trailer_format,omitempty"`
}

// WorktreeProjectConfig holds `[worktree]` configuration settings.
type WorktreeProjectConfig struct {
	Enabled      *bool  `json:"enabled,omitempty"`
	DisabledHint string `json:"disabled_hint,omitempty"`
	SlotPrefix   string `json:"slot_prefix,omitempty"`
}

// OncallProjectConfig holds `[oncall]` configuration settings.
type OncallProjectConfig struct {
	ScheduleFile string `json:"schedule_file,omitempty"`
}

func cfgBoolPtr(v bool) *bool {
	return &v
}

// DefaultProjectConfig returns a ProjectConfig initialized with default settings.
func DefaultProjectConfig() *ProjectConfig {
	return &ProjectConfig{
		Gerrit: GerritProjectConfig{
			Shortlinks:      make(map[string]string),
			SubmodulePolicy: "allow",
		},
		CI: CIProjectConfig{
			HideTagFilters: []string{"hide-in-gerrit:subbuild"},
		},
		Worktree: WorktreeProjectConfig{
			Enabled: cfgBoolPtr(true),
		},
	}
}

// LoadCommandProjectConfig loads the repository ProjectConfig for cmd,
// returning DefaultProjectConfig() only when cmd has no Config attached,
// and propagating any .ghish.toml or git config parse error.
func LoadCommandProjectConfig(cmd *cobra.Command) (*ProjectConfig, error) {
	if cmd == nil {
		return DefaultProjectConfig(), nil
	}
	cfg := GetConfig(cmd)
	if cfg == nil {
		cfg = &Config{Git: DefaultGitRunner}
	}
	ctx := cmd.Context()
	if ctx == nil {
		ctx = context.Background()
	}
	return cfg.LoadProjectConfig(ctx)
}

// WorktreeEnabled returns whether `gh wt` / `gh worktree` commands are enabled
// for the repository (default true).
func (c *ProjectConfig) WorktreeEnabled() bool {
	if c.Worktree.Enabled == nil {
		return true
	}
	return *c.Worktree.Enabled
}

// CheckWorktreeEnabled verifies that `[worktree] enabled` is not set to false
// in `.ghish.toml` (allowing a local `git config ghish.worktree.enabled true`
// override). It reads `.ghish.toml` from disk first so enabled repositories
// incur zero `git config` subprocess overhead.
func CheckWorktreeEnabled(cmd *cobra.Command) error {
	cfg := GetConfig(cmd)
	if cfg == nil {
		return nil
	}
	diskCfg, err := LoadProjectConfigFromDisk(cfg.CWD)
	if err != nil {
		return err
	}
	if diskCfg.WorktreeEnabled() {
		return nil
	}
	pcfg, err := LoadCommandProjectConfig(cmd)
	if err != nil {
		return err
	}
	if pcfg.WorktreeEnabled() {
		return nil
	}
	msg := "worktree commands ('gh wt' / 'gh worktree' / 'gh issue develop --worktree') are disabled for this repository.\n\n" +
		"Why: '[worktree] enabled = false' is configured in .ghish.toml."
	if hint := strings.TrimSpace(pcfg.Worktree.DisabledHint); hint != "" {
		msg += "\n\nAlternative:\n  " + hint
	}
	msg += "\n\nTo re-enable locally:\n  git config --local ghish.worktree.enabled true"
	return fmt.Errorf("%s", msg)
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
	for prefix, host := range shortlinks {
		p := strings.TrimSpace(prefix)
		h := CanonicalGerritHost(host)
		if p == "" || h == "" {
			continue
		}
		if !strings.HasSuffix(p, "/") {
			p += "/"
		}
		list = append(list, gerritShortlink{prefix: p, host: h})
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
	if len(customShortlinks) == 0 {
		return nil
	}
	out := make([]gerritShortlink, len(customShortlinks))
	copy(out, customShortlinks)
	return out
}

// LoadProjectConfig loads and merges `.ghish.toml` files from the git repository root
// down to startDir, and applies `git config ghish.*` overrides on top.
func LoadProjectConfig(ctx context.Context, git GitRunner, startDir string) (*ProjectConfig, error) {
	cfg := DefaultProjectConfig()

	topLevel := ""
	realGit, isReal := asRealGitRunner(git)
	if isReal {
		if startDir == "" {
			if realGit != nil && realGit.Dir != "" {
				startDir = realGit.Dir
			} else if wd, err := os.Getwd(); err == nil {
				startDir = wd
			}
		}
		if startDir != "" {
			if absStart, err := filepath.Abs(startDir); err == nil {
				startDir = absStart
			}
			cand := findGitTopLevelOnDisk(startDir)
			if _, err := os.Stat(filepath.Join(cand, ".git")); err == nil {
				topLevel = cand
			}
		}
	}

	if topLevel == "" && git != nil {
		var out bytes.Buffer
		if err := git.Run(ctx, &out, io.Discard, "rev-parse", "--show-toplevel"); err == nil {
			topLevel = strings.TrimSpace(out.String())
		}
	}

	if startDir == "" {
		if isReal {
			if realGit != nil && realGit.Dir != "" {
				startDir = realGit.Dir
			} else if wd, err := os.Getwd(); err == nil {
				startDir = wd
			}
		} else if topLevel != "" {
			startDir = topLevel
		}
	} else if git != nil {
		if !isReal && topLevel == "" {
			if wd, err := os.Getwd(); err == nil && filepath.Clean(startDir) == filepath.Clean(wd) {
				startDir = ""
			}
		}
	}

	if startDir != "" {
		if absStart, err := filepath.Abs(startDir); err == nil {
			startDir = absStart
		}
		if topLevel != "" {
			if absTop, err := filepath.Abs(topLevel); err == nil {
				topLevel = absTop
			}
			if rel, err := filepath.Rel(topLevel, startDir); err != nil || strings.HasPrefix(rel, "..") {
				topLevel = findGitTopLevelOnDisk(startDir)
			}
		} else {
			topLevel = findGitTopLevelOnDisk(startDir)
		}

		if err := loadProjectConfigTOML(topLevel, startDir, cfg); err != nil {
			return nil, err
		}
	}

	if err := applyGitConfigFromRunner(ctx, git, cfg); err != nil {
		return nil, err
	}

	return cfg, nil
}

// LoadProjectConfigFromDisk loads and merges `.ghish.toml` files from the
// nearest git root down to startDir without spawning any `git` subprocesses.
// Callers that also need `git config ghish.*` overrides should use
// LoadCommandProjectConfig.
func LoadProjectConfigFromDisk(startDir string) (*ProjectConfig, error) {
	cfg := DefaultProjectConfig()
	if startDir == "" {
		return cfg, nil
	}
	if absStart, err := filepath.Abs(startDir); err == nil {
		startDir = absStart
	}
	topLevel := findGitTopLevelOnDisk(startDir)
	if err := loadProjectConfigTOML(topLevel, startDir, cfg); err != nil {
		return nil, err
	}
	return cfg, nil
}

func loadProjectConfigTOML(topLevel, startDir string, dst *ProjectConfig) error {
	for _, dir := range collectConfigDirs(topLevel, startDir) {
		tomlPath := filepath.Join(dir, ".ghish.toml")
		data, err := os.ReadFile(tomlPath)
		if err != nil {
			if errors.Is(err, os.ErrNotExist) {
				continue
			}
			return fmt.Errorf("failed to read %s: %w", tomlPath, err)
		}
		if err := ParseProjectConfigTOML(tomlPath, string(data), dst); err != nil {
			return err
		}
	}
	return nil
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

// HasProjectConfigFileOnDisk reports whether a .ghish.toml file exists on disk
// between the git repository root and startDir.
func HasProjectConfigFileOnDisk(startDir string) bool {
	return hasProjectConfigFileOnDisk(startDir)
}

func hasProjectConfigFileOnDisk(startDir string) bool {
	if startDir == "" {
		return false
	}
	if absStart, err := filepath.Abs(startDir); err == nil {
		startDir = absStart
	}
	topLevel := findGitTopLevelOnDisk(startDir)
	for _, dir := range collectConfigDirs(topLevel, startDir) {
		if _, err := os.Stat(filepath.Join(dir, ".ghish.toml")); err == nil {
			return true
		}
	}
	return false
}

func collectConfigDirs(topLevel, startDir string) []string {
	if topLevel == "" {
		return []string{startDir}
	}
	rel, err := filepath.Rel(topLevel, startDir)
	if err != nil || strings.HasPrefix(rel, "..") {
		return []string{startDir}
	}
	if rel == "." {
		return []string{topLevel}
	}
	parts := strings.Split(rel, string(filepath.Separator))
	dirs := make([]string, 0, len(parts)+1)
	curr := topLevel
	dirs = append(dirs, curr)
	for _, part := range parts {
		if part == "" || part == "." {
			continue
		}
		curr = filepath.Join(curr, part)
		dirs = append(dirs, curr)
	}
	return dirs
}

type tomlProjectConfig struct {
	Gerrit   tomlGerritConfig   `toml:"gerrit"`
	CI       tomlCIConfig       `toml:"ci"`
	Issue    tomlIssueConfig    `toml:"issue"`
	Worktree tomlWorktreeConfig `toml:"worktree"`
	Oncall   tomlOncallConfig   `toml:"oncall"`
}

type tomlGerritConfig struct {
	Host            *string           `toml:"host"`
	Project         *string           `toml:"project"`
	Remote          *string           `toml:"remote"`
	DefaultBranch   *string           `toml:"default_branch"`
	Shortlinks      map[string]string `toml:"shortlinks"`
	SubmodulePolicy *string           `toml:"submodule_policy"`
	ForbidTopics    *bool             `toml:"forbid_topics"`
}

type tomlCIConfig struct {
	BuildbucketProject *string   `toml:"buildbucket_project"`
	Providers          *[]string `toml:"providers"`
	HideTagFilters     *[]string `toml:"hide_tag_filters"`
	LocalPresubmitHint *string   `toml:"local_presubmit_hint"`
}

type tomlIssueConfig struct {
	Host             *string `toml:"host"`
	DefaultComponent any     `toml:"default_component"`
	TrailerFormat    *string `toml:"trailer_format"`
}

type tomlWorktreeConfig struct {
	Enabled      *bool   `toml:"enabled"`
	DisabledHint *string `toml:"disabled_hint"`
	SlotPrefix   *string `toml:"slot_prefix"`
}

type tomlOncallConfig struct {
	ScheduleFile *string `toml:"schedule_file"`
}

func validateSubmodulePolicy(policy string) error {
	switch policy {
	case "allow", "warn-unpushed", "require-pushed", "forbid-manual-rolls":
		return nil
	default:
		return fmt.Errorf("must be one of \"allow\", \"warn-unpushed\", \"require-pushed\", or \"forbid-manual-rolls\", got %q", policy)
	}
}

func validateCIProviders(providers []string) error {
	for _, p := range providers {
		norm := strings.ToLower(strings.TrimSpace(p))
		switch norm {
		case "auto", "buildbucket", "busytown":
		default:
			return fmt.Errorf("must be one of \"auto\", \"buildbucket\", or \"busytown\", got %q", p)
		}
	}
	return nil
}

func parseComponentValue(val any) (int64, error) {
	switch v := val.(type) {
	case int64:
		return v, nil
	case string:
		cleaned := strings.ReplaceAll(strings.TrimSpace(v), "_", "")
		n, err := strconv.ParseInt(cleaned, 10, 64)
		if err != nil {
			return 0, fmt.Errorf("expected integer, got %q", v)
		}
		return n, nil
	default:
		return 0, fmt.Errorf("expected integer, got %T", val)
	}
}

func applyTOMLIssueSection(filePath, section string, src tomlIssueConfig, dst *IssueProjectConfig) error {
	if src.Host != nil {
		dst.Host = *src.Host
	}
	if src.DefaultComponent != nil {
		n, err := parseComponentValue(src.DefaultComponent)
		if err != nil {
			return fmt.Errorf("%s: invalid value for %s.default_component: %w", filePath, section, err)
		}
		dst.DefaultComponent = n
	}
	if src.TrailerFormat != nil {
		dst.TrailerFormat = *src.TrailerFormat
	}
	return nil
}

// ParseProjectConfigTOML parses a `.ghish.toml` document into dst, returning an
// error if any syntax error, unknown section/key, or invalid value type is
// encountered.
func ParseProjectConfigTOML(filePath, content string, dst *ProjectConfig) error {
	if dst == nil {
		return fmt.Errorf("%s: destination ProjectConfig is nil", filePath)
	}
	if dst.Gerrit.Shortlinks == nil {
		dst.Gerrit.Shortlinks = make(map[string]string)
	}

	var raw tomlProjectConfig
	md, err := toml.Decode(content, &raw)
	if err != nil {
		var pe toml.ParseError
		if errors.As(err, &pe) && pe.Position.Line > 0 {
			return fmt.Errorf("%s:%d: %w", filePath, pe.Position.Line, err)
		}
		return fmt.Errorf("%s: %w", filePath, err)
	}

	if undecoded := md.Undecoded(); len(undecoded) > 0 {
		k := undecoded[0]
		switch k[0] {
		case "gerrit", "ci", "issue", "worktree", "oncall":
			return fmt.Errorf("%s: unknown key %q in section [%s]", filePath, strings.Join(k[1:], "."), k[0])
		default:
			if len(k) == 1 && md.Type(k[0]) != "Hash" {
				return fmt.Errorf("%s: key %q outside of any [section]", filePath, k[0])
			}
			return fmt.Errorf("%s: unknown section [%s]", filePath, k[0])
		}
	}

	if raw.Gerrit.Host != nil {
		dst.Gerrit.Host = *raw.Gerrit.Host
	}
	if raw.Gerrit.Project != nil {
		dst.Gerrit.Project = *raw.Gerrit.Project
	}
	if raw.Gerrit.Remote != nil {
		// An empty remote means unset.
		if r := strings.TrimSpace(*raw.Gerrit.Remote); r != "" && !isValidRemoteName(r) {
			return fmt.Errorf("%s: invalid value for gerrit.remote: must be a git remote name, got %q", filePath, *raw.Gerrit.Remote)
		}
		dst.Gerrit.Remote = *raw.Gerrit.Remote
	}
	if raw.Gerrit.DefaultBranch != nil {
		dst.Gerrit.DefaultBranch = *raw.Gerrit.DefaultBranch
	}
	for k, v := range raw.Gerrit.Shortlinks {
		dst.Gerrit.Shortlinks[k] = v
	}
	if raw.Gerrit.SubmodulePolicy != nil {
		if err := validateSubmodulePolicy(*raw.Gerrit.SubmodulePolicy); err != nil {
			return fmt.Errorf("%s: invalid value for gerrit.submodule_policy: %w", filePath, err)
		}
		dst.Gerrit.SubmodulePolicy = *raw.Gerrit.SubmodulePolicy
	}
	if raw.Gerrit.ForbidTopics != nil {
		dst.Gerrit.ForbidTopics = *raw.Gerrit.ForbidTopics
	}

	if raw.CI.BuildbucketProject != nil {
		dst.CI.BuildbucketProject = *raw.CI.BuildbucketProject
	}
	if raw.CI.Providers != nil {
		if err := validateCIProviders(*raw.CI.Providers); err != nil {
			return fmt.Errorf("%s: invalid value for ci.providers: %w", filePath, err)
		}
		dst.CI.Providers = *raw.CI.Providers
	}
	if raw.CI.HideTagFilters != nil {
		dst.CI.HideTagFilters = *raw.CI.HideTagFilters
	}
	if raw.CI.LocalPresubmitHint != nil {
		dst.CI.LocalPresubmitHint = *raw.CI.LocalPresubmitHint
	}

	if err := applyTOMLIssueSection(filePath, "issue", raw.Issue, &dst.Issue); err != nil {
		return err
	}

	if raw.Worktree.Enabled != nil {
		dst.Worktree.Enabled = cfgBoolPtr(*raw.Worktree.Enabled)
	}
	if raw.Worktree.DisabledHint != nil {
		dst.Worktree.DisabledHint = *raw.Worktree.DisabledHint
	}
	if raw.Worktree.SlotPrefix != nil {
		dst.Worktree.SlotPrefix = *raw.Worktree.SlotPrefix
	}

	if raw.Oncall.ScheduleFile != nil {
		dst.Oncall.ScheduleFile = *raw.Oncall.ScheduleFile
	}

	return nil
}

func normalizeGitConfigSubkey(s string) string {
	s = strings.ToLower(strings.TrimSpace(s))
	s = strings.ReplaceAll(s, "_", "")
	s = strings.ReplaceAll(s, "-", "")
	return s
}

func splitCSV(val string) []string {
	parts := strings.Split(val, ",")
	out := make([]string, 0, len(parts))
	for _, p := range parts {
		p = strings.TrimSpace(p)
		if p != "" {
			out = append(out, p)
		}
	}
	return out
}

// applyGitConfigOverrides applies line-format `git config --get-regexp`
// output ("key value" per line) on top of dst.
func applyGitConfigOverrides(output string, dst *ProjectConfig) error {
	return applyGitConfigEntries(parseGitConfigLines(output), dst)
}

// applyGitConfigEntries applies `ghish.*` git config entries on top of dst.
func applyGitConfigEntries(entries []gitConfigEntry, dst *ProjectConfig) error {
	for _, e := range entries {
		key, val := e.key, strings.TrimSpace(e.val)
		if !strings.HasPrefix(key, "ghish.") {
			continue
		}
		rest := strings.TrimPrefix(key, "ghish.")

		if strings.HasPrefix(rest, "gerrit.shortlinks.") {
			prefix := strings.TrimPrefix(rest, "gerrit.shortlinks.")
			if prefix != "" && val != "" {
				dst.Gerrit.Shortlinks[prefix] = val
			}
			continue
		}
		if strings.HasPrefix(rest, "shortlink.") {
			prefix := strings.TrimPrefix(rest, "shortlink.")
			if prefix != "" && val != "" {
				dst.Gerrit.Shortlinks[prefix] = val
			}
			continue
		}

		switch strings.ToLower(rest) {
		case "authmode":
			dst.AuthMode = val
			continue
		case "blockrawpush":
			dst.BlockRawPush = strings.EqualFold(val, "true")
			continue
		}

		section, subkey, found := strings.Cut(rest, ".")
		if !found {
			continue
		}
		normKey := normalizeGitConfigSubkey(subkey)

		switch strings.ToLower(section) {
		case "gerrit":
			switch normKey {
			case "host":
				dst.Gerrit.Host = val
			case "project":
				dst.Gerrit.Project = val
			case "remote":
				if r := strings.TrimSpace(val); r != "" && !isValidRemoteName(r) {
					return fmt.Errorf("invalid git config %s=%q: must be a git remote name", key, val)
				}
				dst.Gerrit.Remote = val
			case "defaultbranch":
				dst.Gerrit.DefaultBranch = val
			case "submodulepolicy":
				if err := validateSubmodulePolicy(val); err != nil {
					return fmt.Errorf("invalid git config %s=%q: %w", key, val, err)
				}
				dst.Gerrit.SubmodulePolicy = val
			case "forbidtopics":
				b, err := strconv.ParseBool(val)
				if err != nil {
					return fmt.Errorf("invalid git config %s=%q: %w", key, val, err)
				}
				dst.Gerrit.ForbidTopics = b
			}

		case "ci":
			switch normKey {
			case "buildbucketproject":
				dst.CI.BuildbucketProject = val
			case "providers":
				arr := splitCSV(val)
				if err := validateCIProviders(arr); err != nil {
					return fmt.Errorf("invalid git config %s=%q: %w", key, val, err)
				}
				dst.CI.Providers = arr
			case "hidetagfilters":
				dst.CI.HideTagFilters = splitCSV(val)
			case "localpresubmithint":
				dst.CI.LocalPresubmitHint = val
			}

		case "issue":
			switch normKey {
			case "host":
				dst.Issue.Host = val
			case "defaultcomponent":
				n, err := strconv.ParseInt(val, 10, 64)
				if err != nil || n <= 0 {
					return fmt.Errorf("invalid git config %s=%q: must be a positive integer component ID", key, val)
				}
				dst.Issue.DefaultComponent = n
			case "trailerformat":
				dst.Issue.TrailerFormat = val
			}

		case "worktree":
			switch normKey {
			case "enabled":
				b, err := strconv.ParseBool(val)
				if err != nil {
					return fmt.Errorf("invalid git config %s=%q: %w", key, val, err)
				}
				dst.Worktree.Enabled = cfgBoolPtr(b)
			case "disabledhint":
				dst.Worktree.DisabledHint = val
			case "slotprefix":
				dst.Worktree.SlotPrefix = val
			}

		case "oncall":
			switch normKey {
			case "schedulefile":
				dst.Oncall.ScheduleFile = val
			}
		}
	}
	return nil
}

const defaultBugTrailerFormat = "Bug: b/{id}"

// ResolveBugTrailerFormat returns the configured bug trailer template from
// `.ghish.toml` / `git config` (`issue.trailer_format`), falling back to
// `"Bug: b/{id}"` when unset.
func ResolveBugTrailerFormat(ctx context.Context, cfg *Config) (string, error) {
	pcfg, err := cfg.LoadProjectConfig(ctx)
	if err != nil {
		return "", err
	}
	if pcfg != nil {
		if fmtStr := strings.TrimSpace(pcfg.Issue.TrailerFormat); fmtStr != "" {
			return fmtStr, nil
		}
	}
	return defaultBugTrailerFormat, nil
}
