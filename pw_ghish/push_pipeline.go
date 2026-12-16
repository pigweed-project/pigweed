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
	"fmt"
	"io"
	"log/slog"
	"net/http"
	"path/filepath"
	"strings"
	"unicode"

	"github.com/spf13/cobra"
)

// LabelVote represents a Gerrit label and score (e.g. "Code-Review", 2).
type LabelVote struct {
	Name  string
	Value int
}

// PushOptions represents options when creating or pushing a patchset to Gerrit.
type PushOptions struct {
	Reviewers  []string
	CC         []string
	Draft      bool
	AutoSubmit bool
	// AutoSubmitLabel names the label to vote when AutoSubmit is set. It is
	// resolved from the labels the host reports (the change's, or the
	// project's for a change that does not exist yet) before the push runs.
	// There is no compiled-in default: a host that names no auto-submit label
	// cannot auto-submit, and is reported rather than guessed at.
	AutoSubmitLabel LabelVote
	// AutoSubmitUnsupported is non-nil when AutoSubmitLabel is a Commit-Queue
	// dry run settled for because the host has no auto-submit label.
	AutoSubmitUnsupported error
	Ready                 bool
	CQ                    int
	CQLabelName           string
	Publish               bool
	Topic                 string
	Hashtags              []string
	ExtraOptions          []string
	OffPeak               bool
	SubmitAt              string
	ChangeNumber          int
	// SourceRef is the local Git commit/ref pushed to refs/for/<branch>.
	// Defaults to "HEAD" when empty.
	SourceRef string
	// StackChangeIDs lists the Change-Ids of the commits pushed with
	// --stack, bottom first. When it has more than one entry, --off-peak and
	// --submit-at schedule every change in it rather than only HEAD. It
	// does not affect the push ref.
	StackChangeIDs []string
}

// sourceRef returns the trimmed SourceRef, defaulting to "HEAD" when empty.
func (o PushOptions) sourceRef() string {
	if ref := strings.TrimSpace(o.SourceRef); ref != "" {
		return ref
	}
	return "HEAD"
}

// formatPushRef formats the git push destination ref, including % options.
func formatPushRef(branch string, opts PushOptions) string {
	ref := "refs/for/" + branch
	var options []string
	for _, r := range opts.Reviewers {
		options = append(options, "r="+r)
	}
	for _, c := range opts.CC {
		options = append(options, "cc="+c)
	}
	if opts.Draft {
		options = append(options, "wip")
	}
	if opts.Ready {
		options = append(options, "ready")
	}
	if opts.Publish {
		options = append(options, "publish-comments")
	}
	cqLabelName := opts.CQLabelName
	if cqLabelName == "" {
		cqLabelName = "Commit-Queue"
	}
	if opts.CQ > 0 {
		options = append(options, fmt.Sprintf("l=%s+%d", cqLabelName, opts.CQ))
	}
	// The name was resolved from the host before the push; an empty one means
	// there was nothing to vote. --cq is an explicit request for a specific
	// score, so it outranks the dry run --auto settles for on a host with no
	// auto-submit label.
	if opts.AutoSubmit && opts.AutoSubmitLabel.Name != "" &&
		!(opts.CQ > 0 && strings.EqualFold(opts.AutoSubmitLabel.Name, cqLabelName)) {
		options = append(options, fmt.Sprintf("l=%s%+d", opts.AutoSubmitLabel.Name, opts.AutoSubmitLabel.Value))
	}
	if opts.Topic != "" {
		options = append(options, "topic="+opts.Topic)
	}
	for _, h := range opts.Hashtags {
		if h != "" {
			options = append(options, "t="+h)
		}
	}
	options = append(options, opts.ExtraOptions...)
	if len(options) > 0 {
		ref += "%" + strings.Join(options, ",")
	}
	return ref
}

// CommonPushFlags holds parsed CLI flags shared between 'gh pr create' and 'gh pr push'.
type CommonPushFlags struct {
	Base        string
	Stack       bool
	NoVerify    bool
	PushOptions PushOptions
}

// AddCommonPushFlags registers common push flags shared across 'gh pr create' and 'gh pr push'.
func AddCommonPushFlags(cmd *cobra.Command) {
	cmd.Flags().StringSliceP("reviewer", "r", []string{}, "Request a review from someone (or @owners for code owners)")
	cmd.Flags().StringSlice("add-reviewer", []string{}, "Alias for --reviewer (ghish-only)")
	_ = cmd.Flags().MarkHidden("add-reviewer")
	cmd.Flags().Bool("owner", false, "Request a review from module code owners (ghish-only)")
	cmd.Flags().Bool("add-owner", false, "Alias for --owner (ghish-only)")
	_ = cmd.Flags().MarkHidden("add-owner")
	cmd.Flags().StringSliceP("cc", "c", []string{}, "CC someone on the change")
	cmd.Flags().BoolP("draft", "d", false, "Mark as work in progress (WIP)")
	cmd.Flags().Bool("auto", false, "Automatically submit change when checks and reviews pass")
	cmd.Flags().Bool("auto-submit", false, "Alias for --auto")
	_ = cmd.Flags().MarkHidden("auto-submit")
	//ghish:flag mode=extension reason="Schedule Gerrit Flow auto-submit across the off-peak window"
	cmd.Flags().Bool("off-peak", false, "Schedule submission via Gerrit Flows during off-peak hours (21:00-03:00 PT/MTV) (ghish-only)")
	//ghish:flag mode=extension reason="Hidden alias for --off-peak"
	cmd.Flags().Bool("nightly", false, "Alias for --off-peak")
	_ = cmd.Flags().MarkHidden("nightly")
	cmd.Flags().String("submit-at", "", "Schedule submission via Gerrit Flows at a specific 24-hour time in PT/MTV (e.g. \"21:45\")")
	cmd.Flags().Int("trigger", 0, "Trigger presubmit / Commit-Queue vote (1 = dry run, 2 = submit; alias --cq)")
	cmd.Flags().Lookup("trigger").NoOptDefVal = "1"
	cmd.Flags().Int("cq", 0, "Commit-Queue vote (1 = dry run, 2 = submit; alias for --trigger)")
	cmd.Flags().Lookup("cq").NoOptDefVal = "1"
	cmd.Flags().Bool("publish", false, "Publish draft comments on push")
	cmd.Flags().StringSliceP("push-option", "o", []string{}, "Raw Gerrit push options (passed via %...)")
	cmd.Flags().Bool("no-verify", false, "Bypass pre-push git hooks")
	cmd.Flags().StringP("base", "B", "", "The branch into which you want your code merged")
	cmd.Flags().Bool("stack", false, "Allow pushing multiple commits as a stack of Gerrit changes")
	cmd.Flags().String("topic", "", "Set Gerrit topic for the change")
	cmd.Flags().StringSlice("hashtag", []string{}, "Add hashtags to the change")
}

// ParseCommonPushFlags parses the common push flags from the Cobra command.
func ParseCommonPushFlags(cmd *cobra.Command) CommonPushFlags {
	reviewers, _ := cmd.Flags().GetStringSlice("reviewer")
	addReviewers, _ := cmd.Flags().GetStringSlice("add-reviewer")
	reviewers = append(reviewers, addReviewers...)
	owner, _ := cmd.Flags().GetBool("owner")
	addOwner, _ := cmd.Flags().GetBool("add-owner")
	if owner || addOwner {
		reviewers = append(reviewers, "@owners")
	}
	cc, _ := cmd.Flags().GetStringSlice("cc")
	draft, _ := cmd.Flags().GetBool("draft")
	ready, _ := cmd.Flags().GetBool("ready")
	auto, _ := cmd.Flags().GetBool("auto")
	autoSubmit, _ := cmd.Flags().GetBool("auto-submit")
	offPeak, _ := cmd.Flags().GetBool("off-peak")
	nightly, _ := cmd.Flags().GetBool("nightly")
	submitAt, _ := cmd.Flags().GetString("submit-at")
	cq, _ := cmd.Flags().GetInt("cq")
	if cmd.Flags().Changed("trigger") {
		cq, _ = cmd.Flags().GetInt("trigger")
	}
	publish, _ := cmd.Flags().GetBool("publish")
	pushOptions, _ := cmd.Flags().GetStringSlice("push-option")
	noVerify, _ := cmd.Flags().GetBool("no-verify")
	base, _ := cmd.Flags().GetString("base")
	stack, _ := cmd.Flags().GetBool("stack")
	topic, _ := cmd.Flags().GetString("topic")
	hashtags, _ := cmd.Flags().GetStringSlice("hashtag")

	return CommonPushFlags{
		Base:     base,
		Stack:    stack,
		NoVerify: noVerify,
		PushOptions: PushOptions{
			Reviewers:    reviewers,
			CC:           cc,
			Draft:        draft,
			Ready:        ready,
			AutoSubmit:   auto || autoSubmit,
			OffPeak:      offPeak || nightly,
			SubmitAt:     submitAt,
			CQ:           cq,
			Publish:      publish,
			Topic:        topic,
			Hashtags:     hashtags,
			ExtraOptions: pushOptions,
		},
	}
}

// validateScheduleFlags holds the --off-peak / --submit-at checks shared by
// `pr create`, `pr push` and `pr merge`: the two are mutually exclusive,
// --submit-at must be "HH:MM" (normalized in place), and neither combines with
// --auto. submitAtSet reports whether --submit-at was passed, even if empty.
// It returns whether a schedule was requested; callers add their own checks
// for flags only they have.
func validateScheduleFlags(offPeak bool, submitAt *string, submitAtSet bool, auto bool) (bool, error) {
	submitAtSet = submitAtSet || *submitAt != ""
	if offPeak && submitAtSet {
		return false, fmt.Errorf("cannot specify both --off-peak and --submit-at")
	}
	if submitAtSet {
		trimmed, err := ValidateScheduleTime(*submitAt)
		if err != nil {
			return false, err
		}
		*submitAt = trimmed
	}
	scheduled := offPeak || submitAtSet
	if scheduled && auto {
		return false, fmt.Errorf("cannot specify both --auto and --off-peak/--submit-at")
	}
	return scheduled, nil
}

// ValidatePushScheduleFlags validates --off-peak and --submit-at flags and
// their mutual exclusivity with --auto, --cq=2 and --draft.
func ValidatePushScheduleFlags(cmd *cobra.Command, opts *PushOptions) error {
	if opts == nil {
		return nil
	}
	submitAtSet := cmd != nil && cmd.Flags().Lookup("submit-at") != nil && cmd.Flags().Changed("submit-at")
	scheduled, err := validateScheduleFlags(opts.OffPeak, &opts.SubmitAt, submitAtSet, opts.AutoSubmit)
	if err != nil || !scheduled {
		return err
	}
	if opts.CQ >= 2 {
		return fmt.Errorf("cannot specify both --cq=2 and --off-peak/--submit-at (use --cq=1 for a dry run)")
	}
	// A draft is marked not ready for review, so scheduling it to submit
	// contradicts the flag the user just passed.
	if opts.Draft {
		return fmt.Errorf("cannot specify both --draft and --off-peak/--submit-at: a work-in-progress change is not ready to submit\n\n"+
			"Drop --draft, or schedule the submit once the change is ready:\n"+
			"  %s pr merge --off-peak", RootCmd.CommandPath())
	}
	return nil
}

// defaultBranch resolves the default target branch (defaults to "main").
func defaultBranch(ctx context.Context, cfg *Config, stderr io.Writer) string {
	if cfg != nil {
		return cfg.ResolveDefaultBranch(ctx)
	}
	return "main"
}

// validateCommitMsgSingleCommit counts local commits ahead of branch and
// rejects commit-message flags whenever pushing HEAD would include more than
// one commit, before any local commit mutation occurs.
func validateCommitMsgSingleCommit(ctx context.Context, cfg *Config, branch, subcmd string) (aheadCount int, hasRemoteRef bool, err error) {
	aheadCount, aheadErr := cfg.GitClient().CountCommitsAhead(ctx, branch)
	if aheadErr != nil {
		if ctx.Err() != nil {
			return 0, false, ctx.Err()
		}
		// Unborn branches or repositories without a local remote-tracking ref
		// have no stack to disambiguate; let the subsequent commit/push path
		// handle or report the underlying Git state directly.
		return 0, false, nil
	}
	if aheadCount > 1 {
		remoteName := cfg.GitClient().ResolveRemote(ctx)
		return aheadCount, true, fmt.Errorf(
			"cannot combine commit-message flags (--title, --body, --body-file, --bug, --fixed) with %d commits ahead of %s.\n\n"+
				"Why: A multi-commit branch contains multiple separate Gerrit changes, so applying commit-message flags on 'gh pr %s' would be ambiguous.\n"+
				"To update commit messages inside a stack before uploading:\n"+
				"  git rebase -i %s/%s\n"+
				"  gh pr %s --stack\n\n"+
				"To inspect your local stack commits:\n"+
				"  git log --oneline %s/%s..HEAD",
			aheadCount, branch, subcmd, remoteName, branch, subcmd, remoteName, branch,
		)
	}
	return aheadCount, true, nil
}

// headRollbackGuard tracks local HEAD and index mutations performed during
// `gh pr create` or `gh pr push` and atomically rolls HEAD (and any `-a`
// auto-staged index entries) back if pre-flight checks or `git push` fail.
type headRollbackGuard struct {
	git             GitClient
	reason          string
	origHEAD        string
	autoStaged      bool
	createdOnUnborn bool
	committed       bool
}

// newHeadRollbackGuard records the initial HEAD SHA before any local commit or
// amend mutation so Rollback can restore it via compare-and-swap on error.
func newHeadRollbackGuard(ctx context.Context, cfg *Config, reason string) *headRollbackGuard {
	git := cfg.GitClient()
	origHEAD, err := git.RevParse(ctx, "HEAD")
	if err != nil {
		origHEAD = ""
	}
	return &headRollbackGuard{
		git:      git,
		reason:   reason,
		origHEAD: origHEAD,
	}
}

// CommitNewAll creates a new commit for staged changes (or modified tracked
// files via -a, recording auto-staging so Rollback restores the index tree).
func (g *headRollbackGuard) CommitNewAll(ctx context.Context, msg string, noVerify bool, stdout, stderr io.Writer) error {
	fmt.Fprintln(stdout, "Creating new commit...")
	autoStaged, err := g.git.CommitNewAll(ctx, msg, noVerify, stdout, stderr)
	if err != nil {
		return fmt.Errorf("error creating commit: %w", err)
	}
	g.autoStaged = autoStaged
	if g.origHEAD == "" {
		g.createdOnUnborn = true
	}
	return nil
}

// AmendMessageIfChanged amends HEAD's commit message when newMsg differs from
// origMsg (modulo trailing newlines), skipping no-op amends.
func (g *headRollbackGuard) AmendMessageIfChanged(ctx context.Context, origMsg, newMsg string, noVerify bool, stdout, stderr io.Writer) error {
	// HeadCommitMessage trims trailing newlines while CommitMessage.Format()
	// appends "\n"; use TrimRight so leading whitespace edits are still detected.
	if strings.TrimRight(origMsg, "\r\n") == strings.TrimRight(newMsg, "\r\n") {
		return nil
	}
	fmt.Fprintln(stdout, "Updating HEAD commit message...")
	if err := g.git.CommitAmendMessage(ctx, newMsg, noVerify, stdout, stderr); err != nil {
		return fmt.Errorf("error updating HEAD commit message: %w", err)
	}
	return nil
}

// AmendWithFlags checks that HEAD is safe to amend, resolves the updated commit
// message from flags, and amends HEAD only when the message changes.
func (g *headRollbackGuard) AmendWithFlags(
	ctx context.Context,
	cmd *cobra.Command,
	trailerFmt string,
	resolved *ResolvedCommitMessageFlags,
) error {
	if err := g.git.CheckAmendAllowed(ctx); err != nil {
		return err
	}
	if g.origHEAD == "" {
		return fmt.Errorf("failed to resolve HEAD before updating commit message")
	}
	origMsg, err := g.git.HeadCommitMessage(ctx)
	if err != nil {
		return fmt.Errorf("failed to read HEAD commit message: %w", err)
	}
	updatedMsg, err := BuildUpdatedCommitMessage(origMsg, trailerFmt, resolved)
	if err != nil {
		return err
	}
	noVerify, _ := cmd.Flags().GetBool("no-verify")
	return g.AmendMessageIfChanged(ctx, origMsg, updatedMsg, noVerify, cmd.OutOrStdout(), cmd.ErrOrStderr())
}

// Keep marks the local commit mutation as finalized so Rollback is a no-op.
func (g *headRollbackGuard) Keep() {
	g.committed = true
}

// Rollback restores HEAD to origHEAD via compare-and-swap (or unwinds a newly
// created commit on an unborn branch) and restores the index tree if
// CommitNewAll auto-staged tracked modifications, unless Keep was called.
func (g *headRollbackGuard) Rollback(ctx context.Context, stderr io.Writer) {
	if g.committed || (g.origHEAD == "" && !g.createdOnUnborn) {
		return
	}
	rbCtx := context.WithoutCancel(ctx)
	curHEAD, err := g.git.RevParse(rbCtx, "HEAD")
	if err != nil || curHEAD == "" || curHEAD == g.origHEAD {
		return
	}
	if g.createdOnUnborn {
		if rbErr := g.git.Run(rbCtx, io.Discard, io.Discard, "update-ref", "-d", "HEAD", curHEAD); rbErr != nil {
			if stderr != nil {
				fmt.Fprintf(stderr, "Warning: failed to roll back unborn HEAD %s: %v\n", curHEAD, rbErr)
			}
			return
		}
		if g.autoStaged {
			if idxErr := g.git.Run(rbCtx, io.Discard, io.Discard, "read-tree", "--empty"); idxErr != nil && stderr != nil {
				fmt.Fprintf(stderr, "Warning: failed to clear index tree: %v\n", idxErr)
			}
		}
		return
	}
	if rbErr := g.git.UpdateHeadRef(rbCtx, g.origHEAD, curHEAD, g.reason); rbErr != nil {
		if stderr != nil {
			fmt.Fprintf(stderr, "Warning: failed to roll back HEAD from %s to %s: %v\n", curHEAD, g.origHEAD, rbErr)
		}
		return
	}
	if g.autoStaged {
		if idxErr := g.git.Run(rbCtx, io.Discard, io.Discard, "read-tree", g.origHEAD); idxErr != nil && stderr != nil {
			fmt.Fprintf(stderr, "Warning: failed to restore index tree to %s: %v\n", g.origHEAD, idxErr)
		}
	}
}

// resolvePushBranch determines the target branch for a push.
// Priority:
// 1. Explicit --base flag
// 2. Tracking branch upstream (@{upstream})
// 3. Remote branch on resolved remote matching current branch name
// 4. Default branch (e.g. main)
func resolvePushBranch(ctx context.Context, cfg *Config, baseFlag string, stderr io.Writer) string {
	if baseFlag != "" {
		return baseFlag
	}
	git := cfg.GitClient()
	// 1. Try tracking upstream (@{upstream})
	if upstream, err := git.RevParse(ctx, "--abbrev-ref", "@{upstream}"); err == nil {
		if idx := strings.IndexByte(upstream, '/'); idx != -1 {
			branch := upstream[idx+1:]
			if branch != "" {
				return branch
			}
		}
	}
	// 2. Check if current local branch matches an existing remote branch
	if curr, err := git.CurrentBranch(ctx); err == nil && curr != "" {
		remote := "origin"
		if cfg != nil {
			remote = cfg.ResolveRemote(ctx)
		} else {
			remote = git.ResolveRemote(ctx)
		}
		if dg, isDefault := git.(*defaultGitClient); isDefault && dg.runsRealGit() {
			// One for-each-ref answers this probe and, if it fails,
			// the default branch's ref probe below. (Mock runners keep
			// the rev-parse probe their scripted answers expect.)
			ok, err := dg.probeRemoteBranch(ctx, remote, curr)
			if err == nil {
				if ok {
					return curr
				}
				return defaultBranch(ctx, cfg, stderr)
			}
			// Fall back to rev-parse, which reports the same thing.
			slog.Debug("for-each-ref probe failed; falling back to rev-parse --verify", "err", err)
		}
		if ok, err := git.VerifyRef(ctx, remote+"/"+curr); err == nil && ok {
			return curr
		}
	}
	// 3. Fall back to default repo branch
	return defaultBranch(ctx, cfg, stderr)
}

// ValidateCommitStack checks if pushing HEAD would push multiple commits ahead of the target branch,
// and validates commit messages and Change-Ids across all commits in the stack when available.
// Returns an actionable error if count > 1 and stack is false.
func ValidateCommitStack(ctx context.Context, git GitClient, branch string, stack bool, commandName string) error {
	return validateCommitStackRef(ctx, git, branch, "", "", stack, commandName)
}

func validateCommitStackRef(ctx context.Context, git GitClient, branch, targetArg, targetSHA string, stack bool, commandName string) error {
	dg, isDefault := git.(*defaultGitClient)
	var count int
	var verifiedBase string
	var countErr error
	if targetSHA != "" {
		count, verifiedBase, countErr = countCommitsAheadTo(ctx, git, branch, targetSHA)
	} else if isDefault {
		count, verifiedBase, countErr = dg.countCommitsAheadRef(ctx, branch)
	} else {
		count, countErr = git.CountCommitsAhead(ctx, branch)
	}
	if countErr != nil {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		return nil
	}
	cleanBranch := sanitizeSingleLineTerminal(branch)
	if count == 0 && commandName == "create" {
		if targetSHA != "" {
			return fmt.Errorf(
				"cannot create a new change for commit %s: 0 commits ahead of target branch %q.\n\n"+
					"Inspect your unpushed commits with:\n"+
					"  git log --oneline origin/%s..HEAD",
				targetArg, cleanBranch, cleanBranch,
			)
		}
		return fmt.Errorf("cannot create a new change: HEAD has 0 commits ahead of target branch %q.\n\n"+
			"In Gerrit, each change corresponds to a local commit.\n"+
			"To create a change, first stage and commit your modifications:\n"+
			"  git add <files>\n"+
			"  git commit -m \"<module>: <summary>\"\n"+
			"  gh pr create", branch)
	}
	if count > 1 && !stack {
		if targetSHA != "" {
			return fmt.Errorf(
				"pushing commit %s would create %d separate Gerrit changes targeting branch %q.\n\n"+
					"  • To upload only %s without earlier unpushed commits, rebase it onto origin/%s first.\n"+
					"  • To upload the full stack of commits, run:\n"+
					"      gh pr create --stack",
				targetArg, count, cleanBranch, targetArg, cleanBranch,
			)
		}
		if commandName == "create" {
			return fmt.Errorf("pushing HEAD would create %d separate Gerrit changes targeting branch %q.\n\nTo target a different base branch, specify:\n  gh pr create --base <branch>\n\nTo create a stack of %d changes, pass --stack", count, branch, count)
		}
		return fmt.Errorf("pushing HEAD would push %d commits targeting branch %q.\n\nTo target a different base branch, specify:\n  gh pr push --base <branch>\n\nTo push a stack of %d changes, pass --stack", count, branch, count)
	}
	if targetSHA != "" {
		return nil
	}

	var commits []StackCommit
	var err error
	if isDefault && verifiedBase != "" {
		commits, err = dg.stackCommitsFrom(ctx, verifiedBase)
	} else {
		commits, err = git.StackCommits(ctx, branch)
	}
	if err != nil {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		return nil
	}
	seenChangeIDs := make(map[string]StackCommit, len(commits))
	for _, c := range commits {
		if err := checkFixupCommitSubject(c.Subject, fmt.Sprintf("%s (%q)", c.Hash, c.Subject), branch); err != nil {
			return err
		}
		commitLabel := fmt.Sprintf("commit %s (%q)", c.Hash, c.Subject)
		if err := CheckGitHubIssueSyntax(c.Body, commitLabel); err != nil {
			return err
		}
		if err := CheckMultipleChangeIDs(c.Body, commitLabel); err != nil {
			return err
		}
		if c.ChangeID == "" {
			return fmt.Errorf("commit %s (%q) in stack is missing a Gerrit Change-Id footer", c.Hash, c.Subject)
		}
		if prev, dup := seenChangeIDs[c.ChangeID]; dup {
			return fmt.Errorf("commits %s (%q) and %s (%q) in the stack share the same Change-Id %s.\n\nEach commit in a Gerrit stack must have a unique Change-Id", prev.Hash, prev.Subject, c.Hash, c.Subject, c.ChangeID)
		}
		seenChangeIDs[c.ChangeID] = c
	}
	return nil
}

// checkPushSubmodulePolicy resolves and caches the Gerrit remote on cfg, gathers stack
// commits when stack is true, and enforces CheckSubmodulePolicy before pushing.
func checkPushSubmodulePolicy(ctx context.Context, cmd *cobra.Command, cfg *Config, existing *ChangeInfo, branch string, stack bool) error {
	return checkPushSubmodulePolicyRef(ctx, cmd, cfg, existing, branch, "", stack)
}

func checkPushSubmodulePolicyRef(ctx context.Context, cmd *cobra.Command, cfg *Config, existing *ChangeInfo, branch, sourceRef string, stack bool) error {
	remote := cfg.ResolveRemote(ctx)
	if cfg.Remote == "" {
		cfg.Remote = remote
	}
	var stackCommits []StackCommit
	if strings.TrimSpace(sourceRef) != "" {
		stackCommits = []StackCommit{{Hash: strings.TrimSpace(sourceRef)}}
	} else if stack {
		stackCommits, _ = cfg.GitClient().StackCommits(ctx, branch)
	}
	return CheckSubmodulePolicy(ctx, cfg.GitClient(), cfg.GetProjectConfig(ctx), existing, remote, branch, stackCommits, cmd.ErrOrStderr())
}

// stackChangeIDsToSchedule returns the Change-Ids of the commits a --stack
// push sends to branch, bottom first, when --off-peak or --submit-at asks for
// them to be scheduled. It returns nil otherwise. It must run before the push:
// it reads the commits between origin/<branch> and HEAD.
func stackChangeIDsToSchedule(ctx context.Context, cfg *Config, branch string, flags CommonPushFlags) ([]string, error) {
	if !flags.Stack || (!flags.PushOptions.OffPeak && flags.PushOptions.SubmitAt == "") {
		return nil, nil
	}
	commits, err := cfg.GitClient().StackCommits(ctx, branch)
	if err != nil {
		return nil, fmt.Errorf("listing the stack to schedule: %w", err)
	}
	ids := make([]string, 0, len(commits))
	for _, c := range commits {
		if c.ChangeID == "" {
			return nil, fmt.Errorf("cannot schedule the stack: commit %s (%q) has no Change-Id", c.Hash, c.Subject)
		}
		ids = append(ids, c.ChangeID)
	}
	return ids, nil
}

// executePush runs git push to Gerrit with the specified push options.
func executePush(ctx context.Context, cmd *cobra.Command, cfg *Config, branch string, pushOpts PushOptions, noVerify bool) error {
	if cmd == nil {
		return fmt.Errorf("internal error: cmd is uninitialized in executePush")
	}
	if cfg == nil {
		return fmt.Errorf("internal error: cfg is uninitialized in executePush")
	}
	refStr := formatPushRef(branch, pushOpts)

	remote := cmp.Or(strings.TrimSpace(cfg.Remote), cfg.GetProjectConfig(ctx).Gerrit.Remote, "origin")

	pushArgs := []string{"push"}
	if noVerify {
		pushArgs = append(pushArgs, "--no-verify")
	}
	srcRef := pushOpts.sourceRef()
	pushArgs = append(pushArgs, remote, srcRef+":"+refStr)

	pushCtx := withGitConfigEnv(ctx, "color.ui", "false")
	outBuf, errBuf, err := runGitWithAuthFallback(pushCtx, cfg.GitClient(), cfg, remote, pushArgs, cmd.ErrOrStderr())
	if err != nil {
		errStr := errBuf.String()
		if strings.Contains(errStr, "missing Change-Id") {
			return fmt.Errorf("remote rejected push because a commit is missing a Change-Id in its footer.\n\nGerrit requires a Change-Id line in each commit message.\nTo resolve this:\n  1. Install the ghish commit-msg hook:\n     ./gh hook install --git\n  2. Amend your commit to generate the Change-Id:\n     git commit --amend --no-edit\n  3. Retry push:\n     ./gh pr push\n\nUnderlying error: %w", err)
		}
		if strings.Contains(strings.ToLower(errStr), "contributor license agreement") || strings.Contains(errStr, "cla.developers.google.com") {
			return fmt.Errorf("remote rejected push because the Google Contributor License Agreement (CLA) has not been signed for your account or commit email.\n\nTo resolve this:\n  1. Sign the CLA at https://cla.developers.google.com/\n  2. Verify your Git author email matches your Gerrit/CLA email:\n     git config user.email\n  3. If you amended user.email, reset the commit author and retry:\n     git commit --amend --reset-author --no-edit\n     ./gh pr push\n\nUnderlying error: %w", err)
		}
		if strings.Contains(errStr, "no new changes") {
			if hasMetadataUpdates(pushOpts) {
				if restErr := applyPushOptionsViaREST(ctx, cmd, cfg, pushOpts); restErr != nil {
					return restErr
				}
				return nil
			}
			return fmt.Errorf("no new changes to push (HEAD is already up-to-date with Gerrit).\n\n" +
				"To push an update, make code changes and commit or amend first:\n" +
				"  git commit --amend\n" +
				"  gh pr push\n\n" +
				"To update change metadata (CQ, topic, reviewers) without a new commit:\n" +
				"  gh pr edit --cq\n" +
				"  gh pr edit --topic <topic>\n" +
				"  gh pr edit --add-reviewer <user>")
		}
		_, _ = cmd.OutOrStdout().Write(outBuf.Bytes())
		_, _ = cmd.ErrOrStderr().Write(errBuf.Bytes())
		return err
	}
	if VerboseFlag {
		_, _ = cmd.OutOrStdout().Write(outBuf.Bytes())
		_, _ = cmd.ErrOrStderr().Write(errBuf.Bytes())
	} else {
		_, _ = io.WriteString(cmd.OutOrStdout(), filterGitPushProgress(outBuf.String()))
		_, _ = io.WriteString(cmd.ErrOrStderr(), filterGitPushProgress(errBuf.String()))
	}

	return scheduleSubmitFlowForPush(cmd, nil, pushOpts, "patchset pushed")
}

func hasMetadataUpdates(opts PushOptions) bool {
	return opts.CQ > 0 || opts.AutoSubmit || opts.OffPeak || opts.SubmitAt != "" ||
		opts.Topic != "" || len(opts.Hashtags) > 0 ||
		opts.Draft || opts.Ready || opts.Publish ||
		len(opts.Reviewers) > 0 || len(opts.CC) > 0
}

func pushSourceTargetArgs(opts PushOptions) []string {
	if srcRef := opts.sourceRef(); srcRef != "HEAD" {
		return []string{srcRef}
	}
	return nil
}

func applyPushOptionsViaREST(ctx context.Context, cmd *cobra.Command, cfg *Config, pushOpts PushOptions) (retErr error) {
	if cmd == nil {
		return fmt.Errorf("internal error: cmd is uninitialized in applyPushOptionsViaREST")
	}
	if cfg == nil {
		return fmt.Errorf("internal error: cfg is uninitialized in applyPushOptionsViaREST")
	}
	var applied bool
	defer func() {
		if retErr != nil && !applied {
			retErr = fmt.Errorf("no new commits to push, and failed to apply metadata updates via Gerrit API: %w", retErr)
		}
	}()

	chCtx, err := ResolveChangeContext(cmd, pushSourceTargetArgs(pushOpts))
	if err != nil {
		return err
	}
	changeID := chCtx.ChangeID

	var autoSubmit AutoSubmitDecision
	if pushOpts.AutoSubmit {
		if pushOpts.AutoSubmitLabel.Name != "" {
			// The push already resolved the label; do not pay for a second
			// round trip to learn the same thing.
			autoSubmit = AutoSubmitDecision{
				Vote:        pushOpts.AutoSubmitLabel,
				Unsupported: pushOpts.AutoSubmitUnsupported,
			}
		} else {
			// The push never got far enough to look the label up (e.g. --base
			// was given, so no change lookup happened). Ask now rather than
			// guess.
			autoSubmit, err = chCtx.DecideAutoSubmit()
			if err != nil {
				return err
			}
		}
	}
	autoSubmitLabel := autoSubmit.Vote

	cqLabelName := pushOpts.CQLabelName
	cqScore := pushOpts.CQ
	if cqScore > 0 && cqLabelName == "" {
		cqLabelName, cqScore = chCtx.ResolveCQVote(cqScore)
	}
	if cqLabelName == "" {
		cqLabelName = "Commit-Queue"
	}

	if cqScore > 0 || pushOpts.Publish || pushOpts.AutoSubmit {
		input := &ReviewInput{}
		labels := map[string]int{}
		if cqScore > 0 {
			labels[cqLabelName] = cqScore
		}
		if pushOpts.AutoSubmit && autoSubmitLabel.Name != "" {
			// --cq is an explicit request for a specific score; the score
			// --auto settled on must not quietly replace it.
			if _, taken := labels[autoSubmitLabel.Name]; !taken {
				labels[autoSubmitLabel.Name] = autoSubmitLabel.Value
			}
		}
		if len(labels) > 0 {
			input.Labels = labels
		}
		if pushOpts.Publish {
			input.Drafts = "PUBLISH_ALL_REVISIONS"
		}
		if err := chCtx.SetReviewRevision("current", input); err != nil {
			action := "updating review on"
			if cqScore > 0 && !pushOpts.Publish {
				action = fmt.Sprintf("setting %s on", cqLabelName)
			} else if pushOpts.Publish && cqScore == 0 && !pushOpts.AutoSubmit {
				action = "publishing drafts on"
			} else if pushOpts.AutoSubmit && cqScore == 0 && !pushOpts.Publish {
				action = "setting auto-submit on"
			}
			return chCtx.FormatError(err, action)
		}
	}

	if pushOpts.Topic != "" {
		if err := chCtx.Client.SetTopic(chCtx.Context, chCtx.ChangeID, pushOpts.Topic); err != nil {
			return chCtx.FormatError(err, "setting topic on")
		}
	}

	if len(pushOpts.Hashtags) > 0 {
		if err := chCtx.Client.SetHashtags(chCtx.Context, chCtx.ChangeID, pushOpts.Hashtags, nil); err != nil {
			return chCtx.FormatError(err, "setting hashtags on")
		}
	}

	if pushOpts.Draft {
		if err := chCtx.SetWorkInProgress(""); err != nil {
			return err
		}
	} else if pushOpts.Ready {
		if err := chCtx.Client.SetReadyForReview(chCtx.Context, chCtx.ChangeID, ""); err != nil {
			return chCtx.FormatError(err, "marking ready for review")
		}
	}

	for _, r := range pushOpts.Reviewers {
		if err := chCtx.Client.AddReviewer(chCtx.Context, chCtx.ChangeID, r, ""); err != nil {
			return chCtx.FormatError(err, fmt.Sprintf("adding reviewer %s to", r))
		}
	}

	for _, c := range pushOpts.CC {
		if err := chCtx.AddCC(c); err != nil {
			return err
		}
	}

	applied = true
	fmt.Fprintf(cmd.OutOrStdout(), "No new commits to push; applied metadata updates to Change %s via Gerrit API.\n", changeID)
	if cqScore > 0 {
		fmt.Fprintf(cmd.OutOrStdout(), "%s+%d set successfully.\n", cqLabelName, cqScore)
	}
	if pushOpts.AutoSubmit && autoSubmitLabel.Name != "" {
		if autoSubmit.Unsupported != nil {
			fmt.Fprintf(cmd.OutOrStdout(), "%s%+d set.\n", autoSubmitLabel.Name, autoSubmitLabel.Value)
		} else {
			fmt.Fprintf(cmd.OutOrStdout(), "Auto-submit enabled (%s%+d).\n", autoSubmitLabel.Name, autoSubmitLabel.Value)
		}
	}
	if pushOpts.Publish {
		fmt.Fprintln(cmd.OutOrStdout(), "Draft comments published successfully.")
	}
	// Scheduled last, after everything else has been applied and reported, so
	// that a failure here is reported as exactly that and not as a failure of
	// the updates above.
	if err := scheduleSubmitFlowForPush(cmd, chCtx, pushOpts, "the change is up to date on Gerrit"); err != nil {
		return err
	}
	return autoSubmit.Unsupported
}

// VerifiedPushState holds verified pre-flight commit information for create and push.
type VerifiedPushState struct {
	CommitMsg      string
	ChangeID       string
	ExistingChange *ChangeInfo
	GerritQueried  bool
}

// queryExistingChangeByID queries Gerrit for the first change matching changeID.
// Returns (change, true) if Gerrit responded definitively (change is nil on 0
// matches or HTTP 404), or (nil, false) if Gerrit could not be queried.
func queryExistingChangeByID(ctx context.Context, client *GerritClient, changeID string, additionalFields ...string) (*ChangeInfo, bool) {
	if client == nil || changeID == "" {
		return nil, false
	}
	changes, err := client.QueryChanges(ctx, changeID, 0, additionalFields...)
	if err != nil {
		if IsGerritHTTPStatus(err, http.StatusNotFound) {
			return nil, true
		}
		return nil, false
	}
	if len(changes) > 0 {
		return &changes[0], true
	}
	return nil, true
}

// DetectClobberedChangeID inspects HEAD@{1} in the local Git reflog when
// HEAD's Change-Id is not found on Gerrit. If HEAD@{1} carried a different
// Change-Id that does exist on Gerrit, it returns that Change-Id and ChangeInfo.
func DetectClobberedChangeID(ctx context.Context, cmd *cobra.Command, cfg *Config, currentChangeID string) (string, *ChangeInfo) {
	if cfg == nil {
		return "", nil
	}
	prevMsg, err := cfg.GitClient().CommitMessage(ctx, "HEAD@{1}")
	if err != nil {
		return "", nil
	}
	prevChangeID := ExtractChangeID(prevMsg)
	if prevChangeID == "" || prevChangeID == currentChangeID {
		return "", nil
	}
	client, err := NewGerritClient(ctx, cmd)
	if err != nil {
		return "", nil
	}
	ch, ok := queryExistingChangeByID(ctx, client, prevChangeID)
	if !ok || ch == nil {
		return "", nil
	}
	return prevChangeID, ch
}

// FormatMissingChangePushError builds the error returned by 'gh pr push' when
// HEAD's Change-Id does not exist on Gerrit, checking HEAD@{1} in the local
// Git reflog to report the exact Change-Id and CL number if it was just clobbered.
func FormatMissingChangePushError(ctx context.Context, cmd *cobra.Command, cfg *Config, state *VerifiedPushState, stack bool) error {
	subject := strings.TrimSpace(strings.SplitN(state.CommitMsg, "\n", 2)[0])
	createCmdStr := "gh pr create"
	if stack {
		createCmdStr = "gh pr create --stack"
	}

	var clobberHint string
	if prevID, prevChange := DetectClobberedChangeID(ctx, cmd, cfg, state.ChangeID); prevChange != nil {
		clobberHint = fmt.Sprintf(
			"\nClobbered Change-Id detected in HEAD@{1}:\n"+
				"  HEAD@{1} had Change-Id: %s (CL #%d: %q)\n"+
				"  Restore 'Change-Id: %s' in HEAD before running 'gh pr push'.\n",
			prevID, prevChange.Number, prevChange.Subject, prevID,
		)
	}

	return fmt.Errorf(
		"no existing Gerrit change found for HEAD's Change-Id %s (%q).\n%s\n"+
			"'gh pr push' updates an existing CL, but no change with this Change-Id exists on Gerrit.\n"+
			"  • If you recently ran 'git commit --amend -m' or rebased, the original Change-Id was replaced.\n"+
			"    Restore the original Change-Id trailer in HEAD before pushing:\n"+
			"      git log -1 --format=%%B HEAD > \"$(git rev-parse --git-dir)/COMMIT_EDITMSG_TMP\"\n"+
			"      # Edit COMMIT_EDITMSG_TMP to restore the original Change-Id: footer\n"+
			"      git commit --amend --only -F \"$(git rev-parse --git-dir)/COMMIT_EDITMSG_TMP\"\n"+
			"  • To create a brand-new CL instead, run:\n"+
			"      %s\n"+
			"  • To bypass this check, pass --force",
		state.ChangeID, subject, clobberHint, createCmdStr,
	)
}

// CheckCommitMessageWarnings inspects a commit message for subject (>72 chars)
// and prose body (>72 chars) line-length violations and returns warning strings.
func CheckCommitMessageWarnings(msg string, label string) []string {
	normalized := strings.ReplaceAll(strings.TrimRight(msg, "\r\n"), "\r\n", "\n")
	if normalized == "" {
		return nil
	}
	lines := strings.Split(normalized, "\n")
	var warnings []string

	subject := strings.TrimSpace(lines[0])
	if len(subject) > 72 {
		warnings = append(warnings, fmt.Sprintf(
			"Warning: %s subject is %d characters (exceeds 72-character limit); amend the commit message (preserving Change-Id:) to shorten it.",
			label, len(subject),
		))
	}

	hasLongBodyLine := false
	for _, line := range lines[1:] {
		trimmed := strings.TrimSpace(line)
		if trimmed == "" {
			continue
		}
		// Skip indented code blocks, trailers, and lines containing URLs.
		if strings.HasPrefix(line, "  ") || strings.HasPrefix(line, "\t") {
			continue
		}
		if trailerRegex.MatchString(trimmed) || cherryPickFooterRegex.MatchString(trimmed) {
			continue
		}
		if strings.Contains(line, "://") {
			continue
		}
		if len(line) > 72 {
			hasLongBodyLine = true
			break
		}
	}
	if hasLongBodyLine {
		warnings = append(warnings, fmt.Sprintf(
			"Warning: %s has body line(s) longer than 72 characters; amend the commit message (preserving Change-Id:) to wrap them.",
			label,
		))
	}
	return warnings
}

// resolveTargetCommitForCreate resolves an optional <commit> argument passed to
// 'gh pr create [<commit>]' into its full SHA. When <commit> is omitted or
// resolves to HEAD, it returns ("", "", nil) so the caller uses the standard
// HEAD path.
func resolveTargetCommitForCreate(ctx context.Context, cfg *Config, targetArg string) (string, string, error) {
	targetArg = strings.TrimSpace(targetArg)
	if targetArg == "" {
		return "", "", nil
	}
	cleanArg := sanitizeSingleLineTerminal(targetArg)
	if strings.HasPrefix(targetArg, "-") {
		return "", "", fmt.Errorf("cannot create change for %q: commit reference must not start with '-'", cleanArg)
	}
	git := cfg.GitClient()
	rawSHA, err := git.RevParse(ctx, "--verify", targetArg+"^{commit}")
	targetSHA := strings.TrimSpace(rawSHA)
	if err != nil || targetSHA == "" {
		return "", "", fmt.Errorf(
			"cannot create change for %q: not a valid local Git commit.\n\n"+
				"Inspect your local commit stack to find the commit hash:\n"+
				"  git log --oneline -n 20",
			cleanArg,
		)
	}
	if headSHA, _ := git.RevParse(ctx, "HEAD"); strings.TrimSpace(headSHA) != "" && targetSHA == strings.TrimSpace(headSHA) {
		return "", "", nil
	}
	return cleanArg, targetSHA, nil
}

func checkFixupCommitSubject(commitMsg, commitRef, branch string) error {
	subject := strings.TrimSpace(strings.SplitN(commitMsg, "\n", 2)[0])
	lowerSubj := strings.ToLower(subject)
	if strings.HasPrefix(lowerSubj, "fixup!") || strings.HasPrefix(lowerSubj, "squash!") || strings.HasPrefix(lowerSubj, "amend!") {
		return fmt.Errorf(
			"commit %s is an unsquashed fixup/squash commit.\n\nRun 'git rebase -i --autosquash origin/%s' before pushing",
			commitRef, branch,
		)
	}
	return nil
}

// VerifyHeadForPush ensures the HEAD commit has a valid Change-Id, checks that
// the commit message contains no GitHub issue syntax or duplicate Change-Ids,
// and optionally queries Gerrit for an existing change matching the Change-Id.
func VerifyHeadForPush(ctx context.Context, cmd *cobra.Command, cfg *Config, queryExisting, noVerify bool) (*VerifiedPushState, error) {
	return verifyHeadForPush(ctx, cmd, cfg, queryExisting, noVerify, nil)
}

func verifyHeadForPush(
	ctx context.Context,
	cmd *cobra.Command,
	cfg *Config,
	queryExisting, noVerify bool,
	prefetched *VerifiedPushState,
) (*VerifiedPushState, error) {
	return verifyCommitForPush(ctx, cmd, cfg, "", "", "", queryExisting, noVerify, prefetched)
}

func verifyCommitForPush(
	ctx context.Context,
	cmd *cobra.Command,
	cfg *Config,
	targetArg, targetSHA, branch string,
	queryExisting, noVerify bool,
	prefetched *VerifiedPushState,
) (*VerifiedPushState, error) {
	var logMsg string
	var err error
	msgLabel := "the HEAD commit message"
	warnLabel := "HEAD commit"
	if targetSHA == "" {
		logMsg, err = ensureChangeID(ctx, cfg, noVerify, cmd.OutOrStdout(), cmd.ErrOrStderr())
		if err != nil {
			return nil, fmt.Errorf("error verifying Change-Id: %w", err)
		}
		if logMsg == "" {
			logMsg, err = cfg.GitClient().HeadCommitMessage(ctx)
			if err != nil {
				return nil, fmt.Errorf("error reading HEAD commit message: %w", err)
			}
		}
	} else {
		logMsg, err = cfg.GitClient().CommitMessage(ctx, targetSHA)
		if err != nil {
			return nil, fmt.Errorf("error reading commit message for %s: %w", targetArg, err)
		}
		subject := strings.TrimSpace(strings.SplitN(logMsg, "\n", 2)[0])
		if err := checkFixupCommitSubject(logMsg, fmt.Sprintf("%s (%q)", targetArg, sanitizeSingleLineTerminal(subject)), sanitizeSingleLineTerminal(branch)); err != nil {
			return nil, err
		}
		msgLabel = fmt.Sprintf("commit %s", targetArg)
		warnLabel = msgLabel
	}
	if err := CheckGitHubIssueSyntax(logMsg, msgLabel); err != nil {
		return nil, err
	}
	if err := CheckMultipleChangeIDs(logMsg, msgLabel); err != nil {
		return nil, err
	}

	for _, w := range CheckCommitMessageWarnings(logMsg, warnLabel) {
		fmt.Fprintln(cmd.ErrOrStderr(), w)
	}

	changeID := ExtractChangeID(logMsg)
	if targetSHA != "" && changeID == "" {
		return nil, fmt.Errorf(
			"commit %s is missing a Gerrit Change-Id trailer.\n\n"+
				"Because %s sits below HEAD, install the commit-msg hook and reword the commit via rebase:\n"+
				"  gh hook install --git\n"+
				"  git rebase -i %s~1",
			targetArg, targetArg, targetArg,
		)
	}
	var existing *ChangeInfo
	var queried bool
	if prefetched != nil && prefetched.ChangeID == changeID {
		existing = prefetched.ExistingChange
		queried = prefetched.GerritQueried
	} else if queryExisting && changeID != "" {
		if client, err := NewGerritClient(ctx, cmd); err == nil {
			// DETAILED_LABELS and SUBMIT_REQUIREMENTS so callers can see which
			// labels and submit requirements this host actually defines instead
			// of guessing names.
			existing, queried = queryExistingChangeByID(ctx, client, changeID, "DETAILED_LABELS", "SUBMIT_REQUIREMENTS")
		}
	}

	return &VerifiedPushState{
		CommitMsg:      logMsg,
		ChangeID:       changeID,
		ExistingChange: existing,
		GerritQueried:  queried,
	}, nil
}

// RequestedTopic returns the topic specified via --topic or -o topic=<name>
// on PushOptions, or an empty string if none was requested.
func RequestedTopic(opts PushOptions) string {
	if strings.TrimSpace(opts.Topic) != "" {
		return strings.TrimSpace(opts.Topic)
	}
	for _, extra := range opts.ExtraOptions {
		if strings.HasPrefix(extra, "topic=") {
			return strings.TrimSpace(strings.TrimPrefix(extra, "topic="))
		}
	}
	return ""
}

// CheckTopicAllowed verifies that setting a Gerrit topic is permitted by the
// repository's TOML configuration and by the change's
// SubmitRequirements (such as Topics-Not-Supported).
func CheckTopicAllowed(ctx context.Context, cfg *Config, existing *ChangeInfo, topic string, commandHint string) error {
	projCfg, err := cfg.LoadProjectConfig(ctx)
	if err != nil {
		return err
	}
	topic = strings.TrimSpace(topic)
	if topic == "" {
		return nil
	}
	if projCfg.Gerrit.ForbidTopics {
		return formatTopicsNotSupportedError(topic, "project configuration (forbid_topics = true)", commandHint)
	}
	if existing != nil {
		for _, sr := range existing.SubmitRequirements {
			if strings.EqualFold(sr.Name, "Topics-Not-Supported") && sr.Status != "NOT_APPLICABLE" {
				return formatTopicsNotSupportedError(topic, "Gerrit submit requirement 'Topics-Not-Supported'", commandHint)
			}
		}
	}
	return nil
}

func formatTopicsNotSupportedError(topic, source, commandHint string) error {
	return fmt.Errorf(
		"cannot set Gerrit topic %q: %s forbids topics on this repository (Topics-Not-Supported).\n\n"+
			"Why: Setting a topic on a change in this repository causes the 'Topics-Not-Supported'\n"+
			"submit requirement to become UNSATISFIED, blocking submission.\n\n"+
			"To proceed:\n"+
			"  • Re-run the command without --topic (or -o topic=...):\n"+
			"      %s\n"+
			"  • If an existing change already has a topic blocking submission, remove it with:\n"+
			"      gh pr edit --remove-topic",
		topic, source, commandHint,
	)
}

func changeWebURL(ctx context.Context, cfg *Config, ch *ChangeInfo) string {
	gerritURL, err := cfg.GerritURL(ctx)
	if err != nil || gerritURL == "" {
		gerritURL = "https://" + cfg.GerritHost(ctx)
	}
	baseURL := strings.TrimSuffix(strings.TrimSuffix(gerritURL, "/"), "/a")
	return fmt.Sprintf("%s/c/%s/+/%d", baseURL, ch.Project, ch.Number)
}

func formatExistingSingleChangeError(ctx context.Context, cfg *Config, changeID string, ex *ChangeInfo) error {
	return formatExistingCommitChangeError(ctx, cfg, changeID, ex, "")
}

func formatExistingCommitChangeError(ctx context.Context, cfg *Config, changeID string, ex *ChangeInfo, targetCommitArg string) error {
	changeURL := changeWebURL(ctx, cfg, ex)
	if cleanArg := sanitizeSingleLineTerminal(strings.TrimSpace(targetCommitArg)); cleanArg != "" {
		return fmt.Errorf("a pull request for Change-Id %s already exists:\n  %s\n\nTo upload a new patchset for commit %s, run:\n  gh pr create %s --force", sanitizeSingleLineTerminal(changeID), changeURL, cleanArg, cleanArg)
	}
	return fmt.Errorf("a pull request for Change-Id %s already exists:\n  %s\n\nTo upload a new patchset, run:\n  gh pr push", sanitizeSingleLineTerminal(changeID), changeURL)
}

func formatBaseCommitCreateHint(idx int, cleanHash string) string {
	if idx != 0 {
		return ""
	}
	return fmt.Sprintf(
		"\n  • To upload only commit %s without pushing commits above it, run:\n      gh pr create %s",
		cleanHash, cleanHash,
	)
}

// VerifyStackChanges inspects all commits in origin/<branch>..HEAD when --stack
// is enabled, emits formatting warnings across the stack, queries Gerrit for each
// commit's Change-Id, prints the stack push plan, and enforces Change-Id continuity:
//   - For 'push', every commit in the stack must match an existing Gerrit change.
//   - For 'create', at least one commit must be new, and no [NEW CL] commit may
//     sit below an [UPDATE] commit in the stack.
func VerifyStackChanges(ctx context.Context, cmd *cobra.Command, cfg *Config, branch string, headState *VerifiedPushState, commandName string) error {
	commits, err := cfg.GitClient().StackCommits(ctx, branch)
	existingHeadFallback := func() error {
		if commandName != "create" || headState == nil || headState.ExistingChange == nil {
			return nil
		}
		if len(commits) == 1 {
			return formatExistingSingleChangeError(ctx, cfg, headState.ChangeID, headState.ExistingChange)
		}
		changeURL := changeWebURL(ctx, cfg, headState.ExistingChange)
		return fmt.Errorf(
			"could not verify all commits in the stack on Gerrit, and HEAD (Change-Id %s) already exists:\n  %s\n\n"+
				"  • Retry 'gh pr create --stack' if Gerrit had a transient error.\n"+
				"  • If every commit in the stack already exists on Gerrit, run:\n"+
				"      gh pr push --stack",
			sanitizeSingleLineTerminal(headState.ChangeID), changeURL,
		)
	}

	if err != nil || len(commits) == 0 {
		return existingHeadFallback()
	}

	for i, c := range commits {
		if i == len(commits)-1 {
			continue // HEAD warnings were already emitted by VerifyHeadForPush.
		}
		for _, w := range CheckCommitMessageWarnings(c.Body, fmt.Sprintf("commit %s (%q)", sanitizeSingleLineTerminal(c.Hash), sanitizeSingleLineTerminal(c.Subject))) {
			fmt.Fprintln(cmd.ErrOrStderr(), w)
		}
	}

	if headState == nil || !headState.GerritQueried {
		return existingHeadFallback()
	}

	client, err := NewGerritClient(ctx, cmd)
	if err != nil {
		return existingHeadFallback()
	}

	existingByIdx := make([]*ChangeInfo, len(commits))
	for i, c := range commits {
		if c.ChangeID == headState.ChangeID {
			existingByIdx[i] = headState.ExistingChange
			continue
		}
		ch, ok := queryExistingChangeByID(ctx, client, c.ChangeID, "SUBMIT_REQUIREMENTS")
		if !ok {
			return existingHeadFallback()
		}
		existingByIdx[i] = ch
	}

	if len(commits) > 1 {
		fmt.Fprintf(cmd.OutOrStdout(), "Stack plan (%d commits -> %s):\n", len(commits), sanitizeSingleLineTerminal(branch))
		for i, c := range commits {
			status := "[NEW CL]"
			if existingByIdx[i] != nil {
				status = fmt.Sprintf("[UPDATE #%d]", existingByIdx[i].Number)
			}
			fmt.Fprintf(cmd.OutOrStdout(), "  %d. %s %-16s %s\n",
				i+1, sanitizeSingleLineTerminal(c.Hash), status, sanitizeSingleLineTerminal(c.Subject))
		}
	}

	if commandName == "push" && existingByIdx[len(commits)-1] == nil {
		return FormatMissingChangePushError(ctx, cmd, cfg, headState, true)
	}

	if commandName == "create" {
		newCount := 0
		for _, ex := range existingByIdx {
			if ex == nil {
				newCount++
			}
		}
		if newCount == 0 {
			if len(commits) == 1 {
				return formatExistingSingleChangeError(ctx, cfg, headState.ChangeID, existingByIdx[0])
			}
			topEx := existingByIdx[len(commits)-1]
			changeURL := changeWebURL(ctx, cfg, topEx)
			return fmt.Errorf(
				"a pull request already exists for all %d commits in stack origin/%s..HEAD (HEAD is Change-Id %s):\n  %s\n\n"+
					"To upload new patchsets for the stack, run:\n  gh pr push --stack",
				len(commits), sanitizeSingleLineTerminal(branch), sanitizeSingleLineTerminal(headState.ChangeID), changeURL,
			)
		}
	}

	if commandName == "push" || commandName == "create" {
		for i, c := range commits {
			if existingByIdx[i] != nil {
				continue
			}
			var existingAbove *ChangeInfo
			var laterC StackCommit
			for j := i + 1; j < len(commits); j++ {
				if existingByIdx[j] != nil {
					existingAbove = existingByIdx[j]
					laterC = commits[j]
					break
				}
			}
			if existingAbove == nil {
				continue
			}
			cleanHash := sanitizeSingleLineTerminal(c.Hash)
			cleanSubj := sanitizeSingleLineTerminal(c.Subject)
			cleanCID := sanitizeSingleLineTerminal(c.ChangeID)
			if commandName == "push" {
				return fmt.Errorf(
					"cannot push stack with 'gh pr push --stack': commit %s (%q) with Change-Id %s does not match any existing change on Gerrit (sits below existing change #%d).\n\n"+
						"  • If a commit's Change-Id was overwritten during 'git commit --amend -m' or 'git rebase',\n"+
						"    restore its original Change-Id trailer before pushing.\n"+
						"  • If you intentionally inserted a new commit below existing CLs in the stack, run:\n"+
						"      gh pr push --stack --force --base %s%s",
					cleanHash, cleanSubj, cleanCID, existingAbove.Number, sanitizeSingleLineTerminal(branch), formatBaseCommitCreateHint(i, cleanHash),
				)
			}
			return fmt.Errorf(
				"stack order error: commit %s (%q, Change-Id %s) has no matching change on Gerrit, "+
					"but sits below existing change #%d (%s %q) in the stack.\n\n"+
					"This can happen when an earlier commit lost its Change-Id during a rebase, or when you inserted a new commit below existing CLs.\n"+
					"  • If accidental, restore the original Change-Id on commit %s.\n"+
					"  • If you intentionally inserted a new commit below existing CLs, run:\n"+
					"      gh pr create --stack --force%s",
				cleanHash, cleanSubj, cleanCID,
				existingAbove.Number, sanitizeSingleLineTerminal(laterC.Hash), sanitizeSingleLineTerminal(laterC.Subject),
				cleanHash, formatBaseCommitCreateHint(i, cleanHash),
			)
		}
	}

	return nil
}

type submoduleModification struct {
	Path    string
	OldSHA  string
	NewSHA  string
	NewMode string
}

// CheckSubmodulePolicy inspects the commits being pushed for gitlink (mode 160000)
// modifications and enforces the repository's submodule policy ("allow",
// "forbid-manual-rolls", "warn-unpushed", "require-pushed") or Gerrit's
// "No-Submodule-Changes" submit requirement.
func CheckSubmodulePolicy(ctx context.Context, git GitClient, pcfg *ProjectConfig, existing *ChangeInfo, remote, branch string, commits []StackCommit, stderr io.Writer) error {
	hasNoSubmoduleSR := false
	if existing != nil {
		for _, sr := range existing.SubmitRequirements {
			if strings.EqualFold(sr.Name, "No-Submodule-Changes") && sr.Status != "NOT_APPLICABLE" {
				hasNoSubmoduleSR = true
				break
			}
		}
	}

	policy := pcfg.Gerrit.SubmodulePolicy
	if hasNoSubmoduleSR {
		policy = "forbid-manual-rolls"
	}
	if policy == "allow" {
		return nil
	}
	if git == nil {
		return nil
	}
	if strings.TrimSpace(remote) == "" {
		remote = "origin"
	}
	if strings.TrimSpace(branch) == "" {
		branch = "main"
	}

	var refs []string
	for _, c := range commits {
		if h := strings.TrimSpace(c.Hash); h != "" {
			refs = append(refs, h)
		}
	}
	if len(refs) == 0 {
		refs = []string{"HEAD"}
	}

	var mods []submoduleModification
	seenPaths := make(map[string]int)
	for _, ref := range refs {
		var buf bytes.Buffer
		if err := git.Run(ctx, &buf, io.Discard, "diff-tree", "--no-commit-id", "-r", ref); err != nil {
			return fmt.Errorf("failed to inspect commit %s for submodule changes: %w", ref, err)
		}
		out := buf.String()
		for _, rawLine := range strings.Split(out, "\n") {
			line := strings.TrimSpace(rawLine)
			if line == "" {
				continue
			}
			line = strings.TrimPrefix(line, ":")
			meta, subPath, hasTab := strings.Cut(line, "\t")
			if !hasTab {
				continue
			}
			subPath = strings.TrimSpace(subPath)
			fields := strings.Fields(meta)
			if len(fields) < 5 {
				continue
			}
			oldMode, newMode, oldSHA, newSHA := fields[0], fields[1], fields[2], fields[3]
			if oldMode != "160000" && newMode != "160000" {
				continue
			}
			mod := submoduleModification{
				Path:    subPath,
				OldSHA:  oldSHA,
				NewSHA:  newSHA,
				NewMode: newMode,
			}
			if idx, exists := seenPaths[subPath]; exists {
				mods[idx].NewSHA = newSHA
				mods[idx].NewMode = newMode
			} else {
				seenPaths[subPath] = len(mods)
				mods = append(mods, mod)
			}
		}
	}

	if len(mods) == 0 {
		return nil
	}

	if policy == "forbid-manual-rolls" {
		source := "project configuration (submodule_policy = \"forbid-manual-rolls\")"
		if hasNoSubmoduleSR {
			source = "Gerrit submit requirement 'No-Submodule-Changes'"
		}
		var paths []string
		for _, m := range mods {
			paths = append(paths, m.Path)
		}
		pathList := strings.Join(paths, " ")
		return fmt.Errorf(
			"cannot push commit with modified git submodule(s) (%s): %s forbids manual submodule rolls.\n\n"+
				"Why: Modifying submodule gitlink entries (mode 160000) in this repository causes the\n"+
				"'No-Submodule-Changes' submit requirement to fail and blocks submission.\n\n"+
				"To revert the accidental submodule modification(s) and proceed:\n"+
				"  git checkout %s/%s -- %s\n"+
				"  git commit --amend --no-edit",
			strings.Join(paths, ", "), source, remote, branch, pathList,
		)
	}

	if policy == "warn-unpushed" || policy == "require-pushed" {
		topLevel, topErr := git.RevParse(ctx, "--show-toplevel")
		topLevel = strings.TrimSpace(topLevel)
		for _, mod := range mods {
			if mod.NewMode != "160000" || mod.NewSHA == "" || strings.Trim(mod.NewSHA, "0") == "" {
				continue
			}
			subDir := mod.Path
			if topErr == nil && topLevel != "" {
				subDir = filepath.Join(topLevel, filepath.FromSlash(mod.Path))
			}
			var buf bytes.Buffer
			branchErr := git.Run(ctx, &buf, io.Discard, "-C", subDir, "branch", "-r", "--contains", mod.NewSHA)
			branchOut := buf.String()
			if branchErr != nil || strings.TrimSpace(branchOut) == "" {
				if policy == "warn-unpushed" {
					if stderr != nil {
						fmt.Fprintf(stderr,
							"Warning: submodule %q points to commit %s which was not found on any remote branch.\n"+
								"  • If this submodule update was accidental, revert it before pushing:\n"+
								"      git checkout %s/%s -- %s && git commit --amend --no-edit\n"+
								"  • If intentional, ensure commit %s is pushed and merged in %q first.\n",
							mod.Path, mod.NewSHA, remote, branch, mod.Path, mod.NewSHA, mod.Path,
						)
					}
				} else {
					return fmt.Errorf(
						"cannot push unpushed submodule commit: submodule %q points to %s, which is not on any remote branch.\n\n"+
							"Why: Project configuration (submodule_policy = \"require-pushed\") requires submodule gitlinks\n"+
							"to reference commits that exist on a remote branch.\n\n"+
							"To resolve:\n"+
							"  • If the submodule modification was accidental, revert it:\n"+
							"      git checkout %s/%s -- %s\n"+
							"      git commit --amend --no-edit\n"+
							"  • If intentional, push the commit in submodule %q first, or fetch its remote branches:\n"+
							"      git -C %s fetch --all",
						mod.Path, mod.NewSHA, remote, branch, mod.Path, mod.Path, subDir,
					)
				}
			}
		}
	}

	return nil
}

func sanitizeSingleLineTerminal(s string) string {
	cleaned := SanitizeUntrustedText(s)
	cleaned = strings.Map(func(r rune) rune {
		if r == '\r' || r == '\n' || r == '\t' {
			return ' '
		}
		if unicode.IsControl(r) {
			return -1
		}
		return r
	}, cleaned)
	return strings.TrimSpace(cleaned)
}
