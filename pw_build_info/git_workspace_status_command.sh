#!/bin/bash

# Copyright 2024 The Pigweed Authors
#
# Licensed under the Apache License, Version 2.0 (the "License"); you may not
# use this file except in compliance with the License. You may obtain a copy of
# the License at
#
#     https://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS, WITHOUT
# WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied. See the
# License for the specific language governing permissions and limitations under
# the License.

# See:
# - https://bazel.build/docs/user-manual#workspace-status-command
# - https://github.com/bazelbuild/bazel/blob/a95f37bb038f/tools/buildstamp/get_workspace_status

# This script will be run bazel when building process starts to
# generate key-value information that represents the status of the
# workspace. The output should be like
#
# KEY1 VALUE1
# KEY2 VALUE2
#
# If the script exits with non-zero code, it's considered as a failure
# and the output will be discarded.
#
# Note that keys starting with "STABLE_" are part of the stable set, which if
# changed, invalidate any stampted targets. Keys which do not start with
# "STABLE_" are part of the volatile set, which will be used but do not
# invalidate stamped targets.

export GIT_OPTIONAL_LOCKS=0

# Bound the size of the STABLE_GIT_LOCAL_COMMITS line. Consumers that need a
# tighter limit truncate further themselves.
readonly MAX_LOCAL_COMMITS=64
# Cap the local tracking-branch (@{u}) walk so stacked local branches resolve
# without hanging on multi-branch tracking cycles.
readonly MAX_UPSTREAM_HOPS=16
readonly TAB=$'\t'
readonly CR=$'\r'
readonly RS=$'\x1e'

emit_unknown() {
    printf 'STABLE_GIT_COMMIT %s\n' "$1"
    printf 'STABLE_GIT_TREE_DIRTY 1\n'
    printf 'STABLE_GIT_BRANCH unknown\n'
    printf 'STABLE_GIT_UPSTREAM unknown\n'
    printf 'STABLE_GIT_MERGE_BASE unknown\n'
    printf 'STABLE_GIT_LOCAL_COMMIT_COUNT 0\n'
    printf 'STABLE_GIT_LOCAL_COMMITS \n'
}

# If we're in a CoG workspace, Git operations are not supported.
# TODO: https://pwbug.dev/381305105 - This may be supported some day.
if [[ "$PWD" == /google/cog/* ]];
then
    emit_unknown UNKNOWN_COG_WORKSPACE
    exit 0;
fi

# Not a git checkout (or git is unavailable): report unknown rather than
# failing the build.
if ! git rev-parse --git-dir >/dev/null 2>&1; then
    emit_unknown unknown
    exit 0
fi

# Current git commit
git_rev=$(git rev-parse HEAD) || exit 1
printf 'STABLE_GIT_COMMIT %s\n' "${git_rev}"

# Check whether there are any uncommitted changes
git diff-index --quiet HEAD --; diff_rc=$?
case $diff_rc in
    0) dirty=0 ;;
    1) dirty=1 ;;
    *) exit 1 ;;
esac
printf 'STABLE_GIT_TREE_DIRTY %s\n' "${dirty}"

# Current branch (or "HEAD" when detached) and tracking/upstream branch.
full_head_ref=$(git symbolic-ref -q HEAD 2>/dev/null || true)
if [[ "${full_head_ref}" == refs/heads/* ]]; then
    git_branch="${full_head_ref#refs/heads/}"
else
    git_branch="HEAD"
fi
printf 'STABLE_GIT_BRANCH %s\n' "${git_branch}"

git_upstream=""
if [[ "${full_head_ref}" == refs/heads/* ]]; then
    probe_branch="${git_branch}"
    for ((i = 0; i < MAX_UPSTREAM_HOPS; ++i)); do
        if ! full_upstream=$(git rev-parse --symbolic-full-name "${probe_branch}@{u}" 2>/dev/null); then
            break
        fi
        if [[ "${full_upstream}" == refs/remotes/* ]]; then
            if git rev-parse --verify -q "${full_upstream}^{commit}" >/dev/null 2>&1; then
                git_upstream="${full_upstream#refs/remotes/}"
            fi
            break
        fi
        if [[ "${full_upstream}" != refs/heads/* ]]; then
            break
        fi
        next_branch="${full_upstream#refs/heads/}"
        if [[ -z "${next_branch}" || "${next_branch}" == "${probe_branch}" ]]; then
            break
        fi
        probe_branch="${next_branch}"
    done
fi
if [[ -z "${git_upstream}" ]]; then
    # origin/HEAD is only trusted when explicitly configured; a stale fallback
    # ref would mislabel already-merged commits as local.
    if origin_head_ref=$(git symbolic-ref -q refs/remotes/origin/HEAD 2>/dev/null) &&
       [[ "${origin_head_ref}" == refs/remotes/* ]] &&
       git rev-parse --verify -q "${origin_head_ref}^{commit}" >/dev/null 2>&1; then
        git_upstream="${origin_head_ref#refs/remotes/}"
    elif [[ "${git_branch}" == "HEAD" ]]; then
        # Detached HEAD has no tracking branch to trust, so do not guess.
        git_upstream="unknown"
    elif git rev-parse --verify -q 'refs/remotes/origin/main^{commit}' >/dev/null 2>&1; then
        git_upstream="origin/main"
    # inclusive-language: disable
    elif git rev-parse --verify -q 'refs/remotes/origin/master^{commit}' >/dev/null 2>&1; then
        git_upstream="origin/master"
    # inclusive-language: enable
    else
        git_upstream="unknown"
    fi
fi
printf 'STABLE_GIT_UPSTREAM %s\n' "${git_upstream}"

# Merge-base with upstream and list of local commits not in upstream.
git_merge_base="unknown"
local_commit_count=0
local_commits_encoded=""
if [[ "${git_upstream}" != "unknown" ]]; then
    upstream_ref="refs/remotes/${git_upstream}"
    if mb=$(git merge-base "${upstream_ref}" HEAD 2>/dev/null) && [[ -n "${mb}" ]]; then
        git_merge_base="${mb}"
        if count=$(git rev-list --count "${upstream_ref}..HEAD" 2>/dev/null); then
            local_commit_count="${count}"
        fi
        if [[ "${local_commit_count}" -gt 0 ]]; then
            while IFS=$'\x1f' read -r commit_head commit_trailers; do
                [[ "${commit_head}" == "${RS}"* ]] || continue
                commit_head=${commit_head#"${RS}"}
                commit_head=${commit_head//"${TAB}"/ }
                commit_head=${commit_head//"${CR}"/ }
                commit_trailers=${commit_trailers//"${TAB}"/ }
                commit_trailers=${commit_trailers//"${CR}"/ }
                [[ -z "${commit_head}" ]] && continue
                entry="${commit_head}"
                if [[ -n "${commit_trailers}" && "${commit_trailers}" != "%(trailers:"* ]]; then
                    entry="${entry} (${commit_trailers})"
                fi
                if [[ -z "${local_commits_encoded}" ]]; then
                    local_commits_encoded="${entry}"
                else
                    local_commits_encoded="${local_commits_encoded}${TAB}${entry}"
                fi
            done < <(
                git -c color.ui=false log --no-show-signature --no-patch \
                    -n "${MAX_LOCAL_COMMITS}" --abbrev=12 \
                    --format='%x1e%h %s%x1f%(trailers:key=Change-Id,key=Reviewed-on,separator=%x2c ,unfold=true)' \
                    "${upstream_ref}..HEAD" 2>/dev/null
            )
        fi
    fi
fi
printf 'STABLE_GIT_MERGE_BASE %s\n' "${git_merge_base}"
printf 'STABLE_GIT_LOCAL_COMMIT_COUNT %s\n' "${local_commit_count}"
printf 'STABLE_GIT_LOCAL_COMMITS %s\n' "${local_commits_encoded}"
