.. _module-pw_ghish-pr:
.. _module-pw_ghish-cli:

===================
Code review (gh pr)
===================
.. pigweed-module-subpage::
   :name: pw_ghish

``./gh pr`` maps GitHub CLI pull request commands (``gh pr``) to **Gerrit Code
Review**. You can create changes, upload new patchsets, edit commit trailers,
reply to inline comment threads, and submit CLs from the command line.

For a step-by-step walkthrough of creating, iterating on, and landing a Gerrit
change, see :ref:`module-pw_ghish-life-of-a-pr`.

---------------
Quick reference
---------------
.. code-block:: console

   # View review status for the current branch and your open CLs:
   $ ./gh pr status

   # Inspect the active change and all inline comment threads:
   $ ./gh pr view --comments

   # Push a local commit as a new Gerrit change and start presubmits:
   $ ./gh pr create -r "reviewer@google.com" --cq --auto

   # Upload a new patchset to the active Gerrit change:
   $ ./gh pr push --cq

   # Stage an inline reply and mark resolved, then batch-publish staged drafts:
   $ ./gh pr comment --path pw_string/string.cc --line 42 -m "Done." --resolved
   $ ./gh pr review --publish

   # Enable automated submission once review and CI checks pass:
   $ ./gh pr merge --auto

---------------------------
Creating changes: pr create
---------------------------
Pushes your local ``HEAD`` commit (or a specific commit ``<commit>`` at the base
of your stack) to Gerrit as a **new** change:

.. code-block:: console

   # Create a CL from HEAD:
   $ ./gh pr create -r "reviewer@google.com" --cq --auto

   # Create a CL for a single commit at the base of a stack without pushing commits above it:
   $ ./gh pr create 1170aeea2 --cq

When ``<commit>`` is specified, it must be a single unpushed commit directly
ahead of ``<base>`` and cannot be combined with ``--stack`` or commit-message
editing flags (``--title``/``--body``/``--body-file``/``--bug``/``--fixed``).

Supported flags
===============
* ``-t, --title <str>``, ``-b, --body <str>``, and ``-F, --body-file <file|->``:
  Create a new Git commit (when on an upstream branch tip) or update your local
  ``HEAD`` commit message before pushing while preserving any existing
  ``Change-Id:`` footer and staged index changes. Multi-commit stacks are
  rejected before amending, and ``HEAD`` rolls back automatically on failure.
* ``--bug <id>`` / ``--fixed <id>``: Add or update ``Bug:`` or ``Fixed:``
  commit trailers on ``HEAD`` (accepts bare IDs, ``b/<id>``, URLs, or ``none``).
* ``-B, --base <branch>``: Target base branch (e.g. ``sandbox/experiment``).
  Defaults to the upstream tracking branch or repository default.
* ``-r, --reviewer <email|@owners>``: Add reviewers to the change (pass
  ``@owners`` or ``--owner`` to automatically select code owners for the
  modified files).
* ``--owner``: Automatically resolve and add code owners for the modified files
  (shorthand for ``-r @owners``).
* ``-c, --cc <email>``: CC users on the change.
* ``--auto`` (alias ``--auto-submit``): Vote the host's auto-submit label upon
  upload.
* ``--off-peak`` / ``--submit-at <HH:MM>``: Schedule submission via a Gerrit
  Flow for off-peak hours (``21:00``–``03:00`` PT/MTV) or a specific 24-hour
  time in PT/MTV. ``--off-peak`` picks a slot from the change number; run
  inside the off-peak window after that slot has passed, it schedules the
  next minute instead of waiting for the next night. At the scheduled time it
  starts a dry run (``Commit-Queue+1``, or ``Presubmit-Ready+1`` on hosts that
  use it) and enables auto-submit, which lands the change once it is
  submittable. A work-in-progress change is marked ready for review. Running
  it again replaces the change's pending schedule rather than adding to it.
  With ``--stack``, every change in the stack is scheduled: the bottom change
  gets its off-peak slot (``--off-peak``) or the requested time
  (``--submit-at``), and each change above it 30 minutes later, even if that
  runs past the off-peak window.
* ``--trigger [1|2]`` (alias ``--cq [1|2]``): Trigger a presubmit /
  Commit-Queue dry run (default ``1`` when omitted; specify ``2`` to submit).
  See :ref:`module-pw_ghish-pr-cq-auto` for how ``--trigger``/``--cq``,
  ``--auto``, and ``pr merge`` interact.
* ``-d, --draft``: Push as a work-in-progress (WIP) draft.
* ``--publish``: Publish pending draft comments on upload.
* ``--stack``: Allow pushing multiple commits as a stack of Gerrit changes.
* ``--force``: Force creation even if a change with this ``Change-Id`` already
  exists on Gerrit. (There is no ``-f`` shorthand because ``gh`` uses ``-f``
  for ``--fill``.)
* ``-o, --push-option <opt>``: Pass Gerrit push options (e.g.
  ``-o topic=my-feature``).
* ``--no-verify``: Bypass local pre-push Git hooks.

Existing change guard
=====================
For a single commit, if a change with the same ``Change-Id`` already exists on
Gerrit, ``pr create`` stops with an error showing the existing change URL and
directs you to use ``pr push`` instead. With ``--stack``, ``pr create``
inspects the full stack: if every commit already exists on Gerrit it directs
you to ``gh pr push --stack``, and if a new commit sits below an existing CL it
prints the stack plan and directs you to ``gh pr create --stack --force``. Pass
``--force`` to bypass this check.

Multi-commit stack guard
========================
In Gerrit, every unpushed commit in your branch history creates a separate
Change List (CL). If more than one commit would be pushed, ``pr create`` stops
and displays the commit count and target branch, requiring ``--stack`` to
proceed:

.. code-block:: console

   $ ./gh pr create --stack

Automated Change-Id injection
=============================
Gerrit requires a ``Change-Id: I...`` footer in each commit message. If your
``HEAD`` commit is missing a ``Change-Id``, ``pr create`` automatically adds a
fresh ``Change-Id`` trailer, placed where Gerrit's ``commit-msg`` hook would put
it, and amends ``HEAD`` before pushing. Non-``HEAD`` ``<commit>`` targets are
not amended automatically and must already have a ``Change-Id`` trailer.

----------------------------
Uploading patchsets: pr push
----------------------------
Uploads local commits to Gerrit as a **new patchset** on an existing change.
Available as ``./gh pr push``, top-level ``./gh push``, or ``./gh pr upload``:

.. code-block:: console

   # Push a new patchset for the current branch:
   $ ./gh pr push

   # Push using the top-level alias:
   $ ./gh push

   # Push, mark ready for review, and auto-assign code owners:
   $ ./gh pr push --owner --ready --auto

   # Update the commit message / bug trailer locally and upload a new patchset:
   $ ./gh pr push --title "pw_foo: Fix edge case" --fixed b/567763970 --cq

   # Push a stack and schedule the bottom change in its off-peak slot and each
   # change above it 30 minutes later:
   $ ./gh pr push --stack --off-peak

   # Push a stack and schedule it from 21:00, one change every 30 minutes
   # (bottom change first):
   $ ./gh pr push --stack --submit-at 21:00

Supported flags
===============
* ``-t, --title <str>``, ``-b, --body <str>``, and ``-F, --body-file <file|->``:
  Update your local ``HEAD`` commit message (``git commit --amend --only``)
  before pushing while preserving the existing ``Change-Id:`` footer and any
  staged index changes. Requires a single unpushed commit ahead of the target
  branch and rolls ``HEAD`` back automatically if uploading fails.
* ``--bug <id>`` / ``--fixed <id>``: Add or update ``Bug:`` or ``Fixed:``
  commit trailers on ``HEAD`` (accepts bare IDs, ``b/<id>``, URLs, or ``none``).
* ``-B, --base <branch>``: Override the target merge branch recorded on Gerrit.
* ``-r, --reviewer <email|@owners>``: Add reviewers to the change (pass
  ``@owners`` or ``--owner`` to automatically select code owners for the
  modified files).
* ``--owner``: Automatically resolve and add code owners for the modified files
  (shorthand for ``-r @owners``).
* ``-c, --cc <email>``: CC users on the change.
* ``--ready``: Mark the change as ready for review (removes WIP status).
* ``-d, --draft``: Mark the change as a work-in-progress (WIP) draft.
* ``--auto`` (alias ``--auto-submit``): Vote the host's auto-submit label.
* ``--off-peak`` / ``--submit-at <HH:MM>``: Schedule submission via a Gerrit
  Flow for off-peak hours (``21:00``–``03:00`` PT/MTV) or a specific 24-hour
  time in PT/MTV. ``--off-peak`` picks a slot from the change number; run
  inside the off-peak window after that slot has passed, it schedules the
  next minute instead of waiting for the next night. At the scheduled time it
  starts a dry run (``Commit-Queue+1``, or ``Presubmit-Ready+1`` on hosts that
  use it) and enables auto-submit, which lands the change once it is
  submittable. A work-in-progress change is marked ready for review. Running
  it again replaces the change's pending schedule rather than adding to it.
  With ``--stack``, every change in the stack is scheduled: the bottom change
  gets its off-peak slot (``--off-peak``) or the requested time
  (``--submit-at``), and each change above it 30 minutes later, even if that
  runs past the off-peak window.
* ``--trigger [1|2]`` (alias ``--cq [1|2]``): Trigger a presubmit /
  Commit-Queue dry run (default ``1`` when omitted; specify ``2`` to submit).
  If the local commit matches the latest patchset on Gerrit, votes are applied
  via the Gerrit REST API without re-pushing.
* ``--publish``: Publish pending draft comments on upload.
* ``--stack``: Allow pushing multiple commits as a stack of Gerrit changes.
* ``--force``: Force upload even if no change with this ``Change-Id`` exists on
  Gerrit.
* ``-o, --push-option <opt>``: Pass Gerrit push options (e.g.
  ``-o topic=my-feature``).
* ``--no-verify``: Bypass local pre-push Git hooks.

Target branch discovery and stack guard
=======================================
When updating an existing change, ``pr push`` queries Gerrit by the commit's
``Change-Id`` to determine the target branch recorded on the server (for
example, ``sandbox/my-experiment``) and pushes to
``refs/for/<recorded-branch>``. Use ``-B, --base <branch>`` to override the
target branch explicitly. If no change matching ``HEAD``'s ``Change-Id`` exists
on Gerrit (for example, if ``git commit --amend -m`` replaced the original
``Change-Id``), ``pr push`` inspects ``HEAD@{1}`` in the local Git reflog,
reports the exact clobbered ``Change-Id`` and CL number if ``HEAD@{1}`` matched
an existing change on Gerrit, and directs you to restore the original
``Change-Id`` or run ``pr create`` (pass ``--force`` to bypass).

Like ``pr create``, ``pr push`` requires ``--stack`` when uploading multiple
unpushed commits. With ``--stack``, both commands verify every commit in the
stack for missing, multiple, or duplicate ``Change-Id`` trailers, unsquashed
``fixup!``/``squash!`` commits, and stack ``Change-Id`` continuity (requiring
``--force`` when a new commit sits below an existing CL).

-------------------------
Editing metadata: pr edit
-------------------------
Updates reviewers, CCs, assignees, topic, hashtags, and votes of an existing change
through the Gerrit REST API without pushing a new patchset:

.. code-block:: console

   # Add a reviewer and trigger a presubmit / CQ dry run:
   $ ./gh pr edit 413992 --add-reviewer colleague@google.com --trigger

   # Set a Gerrit topic and add hashtags:
   $ ./gh pr edit 413992 --topic my-feature --add-hashtag triage

   # Take yourself out of the attention set and put a reviewer in it:
   $ ./gh pr edit 413992 --remove-attention me --add-attention colleague@google.com

Supported flags
===============
* ``--add-reviewer <email|@owners>`` / ``--remove-reviewer <email>``: Add or
  remove reviewers (pass ``@owners`` or ``--add-owner`` to automatically select
  code owners for the modified files).
* ``--add-owner``: Automatically resolve and add code owners for the modified
  files (shorthand for ``--add-reviewer @owners``).
* ``--add-cc <email>`` / ``--remove-cc <email>``: Add or remove CC
  recipients on the change.
* ``--add-assignee <email>`` / ``--remove-assignee <email>``: Add or remove
  assignees. ``--remove-assignee`` removes the user as a reviewer.
* ``--add-attention <email|me>`` / ``--remove-attention <email|me>``: Add a
  user to, or remove them from, the change's attention set without changing
  their reviewer or CC status. ``me`` (or ``@me``) means yourself. These use
  Gerrit's attention set endpoints, so no change message is posted.
* ``--add-label <Label=Value>``: Apply a Gerrit label vote (e.g.
  ``--add-label Commit-Queue=1``).
* ``--trigger [0|1|2]`` (alias ``--cq [0|1|2]``): Vote on ``Commit-Queue`` or
  ``Presubmit-Ready`` (default ``1``; ``0`` removes vote).
* ``--topic <str>`` / ``--remove-topic``: Set or remove the Gerrit topic.
* ``--add-hashtag <str>`` / ``--remove-hashtag <str>``: Add or remove Gerrit
  hashtags.

Editing commit messages and bug trailers
========================================
Pass commit-message flags directly to ``./gh pr push`` (or ``./gh pr create``
for a new CL) to update ``HEAD``'s message or bug trailers without clobbering
``Change-Id:``:

.. code-block:: console

   # Update commit title, body, or bug trailers and upload a patchset:
   $ ./gh pr push --title "pw_string: Fix bounds check" --fixed b/315378787

   # Read a multi-line commit body from a file or stdin preserving trailers:
   $ ./gh pr push -F commit_body.txt

Passing ``--title``, ``--body``, ``-F``/``--body-file``, ``--bug``, or
``--fixed`` to ``./gh pr edit`` fails immediately without contacting Gerrit and
directs you to ``gh pr push``.

For an earlier commit in a multi-CL stack, update commit messages locally with
``git rebase -i`` (retaining every commit's ``Change-Id:`` footer, or only the
earliest commit's ``Change-Id:`` when squashing), then run
``./gh pr push --stack``.

GitHub ``#123`` closing keyword guard
=====================================
Gerrit ignores GitHub prose keywords like ``Fixes #456``. If ``pr create`` or
``pr push`` detects ``close``/``fix``/``resolve #<number>`` in a commit
message, it stops and directs you to use ``Bug: b/<id>`` or ``Fixed: b/<id>``
trailers instead.

-----------------------------
Inspecting changes and status
-----------------------------

Review dashboard: ``pr status``
===============================
Displays a summary of:

1. **Current branch**: Shows the active change number, title, target branch,
   patchset number, submittability, label votes (e.g. ``Code-Review``,
   ``Presubmit-Verified``, ``Lint``), tryjob check status, and a summary of
   unresolved comment threads and unpublished drafts (previewing up to two
   unresolved threads and standalone ``[DRAFT]`` comments inline with
   ``[PS<N>]`` tags and message snippets).
2. **Created by you**: Lists open changes you authored (scoped to the last 30
   days by default).
3. **Requesting a code review from you**: Lists changes awaiting your review
   (scoped to the last 30 days by default).

.. code-block:: console

   # Default view (last 30 days + active branch):
   $ ./gh pr status

   # Include open changes older than 30 days:
   $ ./gh pr status --all

Listing open changes: ``pr list``
=================================
Lists open changes for the current repository (automatically scoped to the
current Git remote's Gerrit project; pass ``--all-projects`` to query across all
projects on the Gerrit host):

.. code-block:: console

   $ ./gh pr list
   $ ./gh pr list --all-projects
   $ ./gh pr list --limit 10 --state open
   $ ./gh pr list --author "hepler@google.com" --base main
   $ ./gh pr list --json number,title,state,branch

Inspecting a change: ``pr view``
================================
Displays change metadata, including an answer-first ``Verdict:`` and actionable
``Next:`` hint, owner, reviewers, attention set status, and current review
scores. When called without arguments, ``pr view`` inspects the active change
for your current branch:

.. code-block:: console

   # View active change on current branch:
   $ ./gh pr view

   # Include inline comment threads and unpublished drafts grouped by file and line:
   $ ./gh pr view 413992 --comments

   # Expand all comment threads (including resolved threads) without folding:
   $ ./gh pr view 413992 --comments --all

   # Output JSON (strictly validated against supported fields, including comments and drafts):
   $ ./gh pr view 413992 --json number,title,state,author,files,bug,bugs,comments,drafts

``pr view --comments`` renders each thread with its ``[PS<N>]`` patchset tag,
``[DRAFT]`` indicator, and ``[resolved]`` / ``[unresolved]`` status (or
``Comments: None`` when no comments or drafts exist). By default, resolved
threads are omitted with a summary count when unresolved threads exist (or when
more than two resolved threads exist), and unresolved threads beyond the first
five are folded into one-line previews; pass ``--all`` to expand all threads in
full.

``pr view --json bug,bugs`` parses commit message trailers on the patchset:
``bug`` returns a comma-separated string, while ``bugs`` returns objects with
``{"id": "b/123456", "closes": true}`` (``true`` for ``Fixed:``, ``false`` for
``Bug:``).

Viewing patch diffs: ``pr diff``
================================
Displays the unified diff of the latest patchset, or a specific revision.
Diffs larger than 400 lines automatically fold generated/lockfile sections and
truncate remaining files with an explicit recovery footer; pass ``--all`` to
view the full untruncated diff or ``--path <pattern>`` to filter to matching
files:

.. code-block:: console

   $ ./gh pr diff
   $ ./gh pr diff 413992
   $ ./gh pr diff 413992/2
   $ ./gh pr diff 413992 --all
   $ ./gh pr diff 413992 --path pw_ghish/view.go

Local checkout and cherry-pick
==============================
Fetch a remote patchset into your local checkout:

.. code-block:: console

   # Fetch and checkout change at FETCH_HEAD:
   $ ./gh pr checkout 413992

   # Checkout a specific patchset:
   $ ./gh pr checkout 413992/3

   # Cherry-pick a change onto the current branch:
   $ ./gh pr cherry-pick 413992

----------------------------------
Reviewing, commenting, and landing
----------------------------------

Reviewing changes: ``pr review``
================================
Submits review scores, Commit-Queue votes, or staged draft comments on a Gerrit
CL (pass ``-m, --message``, ``-b, --body``, or ``-F, --body-file <file|->`` to
attach a review message from a file or ``stdin``):

.. code-block:: console

   # Trigger Commit-Queue dry run on the active change (Commit-Queue+1):
   $ ./gh pr review --cq

   # Approve active change (Code-Review+2) and trigger CQ dry run:
   $ ./gh pr review --approve --cq

   # Approve a specific change with a comment:
   $ ./gh pr review 413992 --approve -m "Looks good."

   # Vote Code-Review-1 with a comment:
   $ ./gh pr review 413992 --request-changes -m "Please address formatting."

   # Publish all staged draft comments on the change without uploading a patchset:
   $ ./gh pr review 413992 --publish

.. note::

   In ``googler`` mode, positive ``Code-Review`` votes require BeyondCorp device
   trust (Corp SSO) on changes with an applicable ``Review-Enforcement`` submit
   requirement; ``pr review`` exits with code ``4`` instead of sending or
   falling back to OAuth2 Bearer (comments, ``Code-Review`` 0/-1, and
   ``Commit-Queue`` votes are unaffected; see :ref:`module-pw_ghish-auth`).

Posting inline comments: ``pr comment``
=======================================
Posts change-level, file-level, or inline review comments (via ``-m, --message``,
``-b, --body``, or ``-F, --body-file <file|->``; pass ``-`` to read from
standard input). When ``--path`` (and optionally ``--line``) is provided,
``pw_ghish`` checks for an existing thread at that target across patchsets and
stages your comment as an unpublished server-side draft reply by default
(matching the Gerrit Web UI). You can then publish all staged drafts in a single
review via ``./gh pr review --publish`` (or ``./gh pr push --publish``), or pass
``--publish`` to publish a single inline comment immediately while keeping any
other unrelated drafts private (``Drafts: KEEP``):

.. code-block:: console

   # Stage an inline reply and mark as resolved (unpublished draft by default):
   $ ./gh pr comment 413992 --path pw_string/string.cc --line 42 \
       -m "Fixed, using pw::Status." --resolved

   # Publish all staged draft replies in a single review:
   $ ./gh pr review 413992 --publish

   # Publish a single inline comment immediately without staging:
   $ ./gh pr comment 413992 --path pw_string/string.cc --line 42 \
       -m "Fixed, using pw::Status." --resolved --publish

   # Pipe a multi-line comment from stdin via a heredoc (avoids shell escaping):
   $ ./gh pr comment 413992 --path pw_string/string.cc --line 42 --body-file - --draft <<'EOF'
   Consider using `pw::InlineString` here instead of a raw `char[]` buffer.
   EOF

   # Delete an unpublished draft comment on a file and line:
   $ ./gh pr comment 413992 --path pw_string/string.cc --line 42 --delete-draft

   # Explicitly target or disambiguate a specific patchset:
   $ ./gh pr comment 413992/1 --path pw_string/string.cc --line 42 -m "Ack."

When staging a draft on a thread or line that already has an unpublished draft
from you, ``pw_ghish`` updates that draft in place (preserving ``Side`` and
character ``Range``) rather than creating a duplicate draft. If multiple
unpublished drafts exist at the same location across different patchsets,
``pr comment`` refuses to guess and prompts you to disambiguate with
``--patchset <N>`` or ``<id>/<N>``. ``--resolved`` requires ``--path`` (and
``--line`` for inline threads) so a change-level comment cannot accidentally
resolve a thread. New threads, including change-level drafts staged with
``--draft``, open as unresolved.

Comments written by a coding agent are marked as AI-generated (Gerrit's
``is_ai`` comment field), which Gerrit shows with a Gemini icon. ``pr comment``
and ``pr review`` take ``--agent=auto|true|false``:

* ``auto`` (the default) marks comments when ghish runs under a coding agent,
  detected the same way as ghish's other agent-aware behavior (for example
  ``AI_AGENT``, ``ANTIGRAVITY_AGENT``, ``CLAUDECODE``, or ``GEMINI_CLI``).
* ``--agent`` (or ``--agent=true``) and ``--agent=false`` override detection.
  ``--agent=false`` also clears the mark when updating an existing draft.

Gerrit review messages cannot be marked, so when a change-level comment or a
``pr review`` message is marked as AI-generated, ghish posts it as a
patchset-level comment in the same review instead of as the review message.

.. code-block:: console

   # Post a human-written reply from inside an agent session:
   $ ./gh pr comment 413992 --path pw_string/string.cc --line 42 \
       -m "Ack." --agent=false

Lifecycle transitions: ``pr ready``, ``pr close``, and ``pr reopen``
====================================================================
Control the work-in-progress (WIP) and abandoned state of a change:

.. code-block:: console

   # Mark a WIP change ready for review:
   $ ./gh pr ready 413992

   # Mark ready for review and assign module code owners:
   $ ./gh pr ready 413992 --owner

   # Convert an active change back to WIP (draft) with a message:
   $ ./gh pr ready 413992 --undo -m "Holding for upstream refactor."

   # Abandon or restore a change in Gerrit:
   $ ./gh pr close 413992
   $ ./gh pr reopen 413992

Automatic code-owner selection: ``--owner`` and ``@owners``
-----------------------------------------------------------
Whereas GitHub automatically assigns ``CODEOWNERS`` when a pull request leaves
draft state, Gerrit's ``code-owners`` plugin does not automatically add
reviewers when a CL is uploaded or marked ready. Pass ``--owner`` on
``pr ready``, ``pr create``, or ``pr push``, ``--add-owner`` on ``pr edit``,
or ``@owners`` to ``-r, --reviewer`` / ``--add-reviewer`` to resolve and add
the appropriate module owners for the CL's touched files:

.. code-block:: console

   $ ./gh pr ready --owner
   $ ./gh pr push --ready --owner
   $ ./gh pr edit --add-owner

``--owner`` / ``@owners`` queries Gerrit's ``code-owners`` API and local
``OWNERS`` files to select the minimal set of non-author module owners covering
the modified directories, falling back to the project's review rotation (such
as ``gwsq-pigweed``) when no module-specific owner applies.

Checking CI status: ``pr checks``
=================================
``./gh pr checks`` queries LUCI Buildbucket tryjobs as well as Gerrit
``SubmitRequirements`` and automated verification labels (such as
``Android-Build-Verified``, ``Presubmit-Verified``, ``Lint-Verified``, and
``Kokoro``) for the active change. It returns exit code ``0`` when all blocking
checks and automated Gerrit gates pass, ``8`` while running or pending, and
``1`` on failure:

.. code-block:: console

   $ ./gh pr checks
   $ ./gh pr checks --watch --fail-fast
   $ ./gh pr checks --all

The default output ends with a ``Verdict:``/``Next:`` footer naming the single
next command; in that mode the ``Error:`` line on stderr is a one-line summary
(``--json`` and ``--template`` keep the full remediation text).

For full documentation on ``pr checks`` and ``gh run``, see
:ref:`module-pw_ghish-run`.

Submitting changes: ``pr merge``
================================
Submits a change to the target branch:

.. code-block:: console

   # Enable automated submission once presubmits and reviews pass (recommended):
   $ ./gh pr merge 413992 --auto

   # Trigger Commit-Queue+2 submission directly:
   $ ./gh pr merge 413992 --cq

   # Schedule off-peak submission (21:00-03:00 PT/MTV) via Gerrit Flows:
   $ ./gh pr merge 413992 --off-peak

   # Schedule submission at a specific 24-hour time in PT/MTV via Gerrit Flows:
   $ ./gh pr merge 413992 --submit-at 20:30

   # Attempt immediate submit (requires all checks and approvals to already be satisfied):
   $ ./gh pr merge 413992

If you run ``./gh pr merge`` without flags while submit requirements are still
pending, Gerrit returns HTTP 409 Conflict and ``pw_ghish`` prints the command to
enable ``--auto`` or ``--cq``.

``--off-peak`` and ``--submit-at`` require Gerrit Flows (Gerrit 3.13 or later
with a flow service installed). ``pw_ghish`` asks Gerrit whether flows are
enabled for the change before modifying it, and fails with a suggested
``--auto`` or ``--cq`` command if they are not. ``pr push`` asks before pushing.
``pr create`` can only ask once the change exists, so on a host without flows
the change is created and only the schedule fails.

A change that was just pushed may not have replicated to every Gerrit mirror
yet, so ``pr create`` and ``pr push`` retry scheduling after 1, 2, 4, and 8
seconds while Gerrit answers 404, 429, or 5xx.

.. _module-pw_ghish-pr-cq-auto:

Disambiguating ``--cq``, ``--auto``, and ``pr merge``
=====================================================
In GitHub, pushing a branch automatically triggers CI and ``gh pr merge`` merges
the branch directly. In Gerrit and LUCI, code uploads, presubmit dry runs
(``Commit-Queue+1`` or ``Presubmit-Ready+1``), auto-submit
(``Pigweed-Auto-Submit+1`` or ``Auto-Submit+1``), and final submission
(``Commit-Queue+2``) are controlled by Gerrit label votes.

``pw_ghish`` dynamically inspects the Gerrit change's available labels when
applying ``--cq``, ``--auto``, and ``pr review --approve``:

* **Presubmit / CQ label**: Automatically votes ``Commit-Queue`` or
  ``Presubmit-Ready`` depending on which label the Gerrit project defines, and
  clamps ``--cq`` to the label's maximum supported value.
* **Approval score**: ``pr review --approve`` inspects the ``Code-Review``
  label's allowed ``Values`` map on the change and votes the maximum allowed
  positive score (``+2`` on standard Gerrit hosts, or ``+1`` on repositories
  configured with a ``-1..+1`` scale).
* **Topics-Not-Supported pre-flight guard**: If a project sets a
  ``Topics-Not-Supported`` Gerrit submit requirement or ``forbid_topics = true``
  in ``.ghish.toml``, ``pr create``, ``pr push``, and ``pr edit`` reject
  ``--topic`` and ``-o topic=...`` before pushing.

You can apply these votes either **when uploading a patchset** (via flags on
``pr create`` or ``pr push``) or **on an existing patchset without pushing
code** (via ``pr review`` or ``pr merge``):

.. list-table::
   :header-rows: 1
   :widths: 26 26 24 24

   * - Action
     - Gerrit Vote / API
     - During Upload
     - Without Upload
   * - **Run CI tryjobs (dry run)**
     - ``Commit-Queue+1`` (or ``Presubmit-Ready+1``)
     - ``./gh pr push --cq``
     - ``./gh pr review --cq``
   * - **Arm auto-submit**
     - ``Pigweed-Auto-Submit+1`` (or ``Auto-Submit+1``)
     - ``./gh pr push --auto``
     - ``./gh pr merge --auto``
   * - **Schedule off-peak submit**
     - Gerrit Flow (``Commit-Queue+1`` + auto-submit at ``21:00``–``03:00`` PT)
     - ``./gh pr push --off-peak``
     - ``./gh pr merge --off-peak``
   * - **Submit via Commit Queue**
     - ``Commit-Queue+2`` (requires ``Code-Review+2``)
     - ``./gh pr push --cq=2``
     - ``./gh pr merge --cq``
   * - **Direct REST submit**
     - Gerrit ``SubmitChange`` API (requires all gates green)
     - *(n/a)*
     - ``./gh pr merge``

.. tip::

   Note the difference in ``--cq`` defaults: ``pr push --cq`` and
   ``pr review --cq`` default to ``+1`` (a presubmit dry run),
   whereas ``pr merge --cq`` votes ``+2`` to land the change.

.. _module-pw_ghish-pr-targeting:

-----------------
Targeting changes
-----------------
Every ``./gh pr`` subcommand that accepts an optional ``[<id>]`` target (such
as ``view``, ``diff``, ``checkout``, ``checks``, ``review``, ``comment``,
``merge``, ``close``, ``reopen``, ``ready``, and ``edit``) supports the
following target formats:

* **Omitted argument**: Resolves the active change from your current Git branch
  or ``HEAD`` commit ``Change-Id``.
* **Change number**: A numeric Gerrit change ID (e.g. ``472267``) or change ID
  with patchset suffix (e.g. ``472267/3``).
* **Gerrit URL**: Full web or REST URLs (e.g.
  ``https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/472267`` or
  ``https://pigweed-review.googlesource.com/c/pigweed/pigweed/+/472267/3``).
  The Gerrit host in the URL is used automatically unless ``--host`` is
  specified.
* **Shortlink**: Built-in shortlinks such as ``pwrev/472267``,
  ``pwrev.dev/i/472267``, ``fxrev/472267``, ``fxr/472267``,
  ``fxrev.dev/i/472267``, ``ag/472267``, ``aosp/472267``, ``crrev.com/c/472267``,
  or ``crrev.com/i/472267`` (including ``go/<shortlink>`` and
  ``goto.google.com/<shortlink>`` forms), plus any custom shortlink prefixes
  configured under ``[gerrit.shortlinks]`` in ``~/.config/ghish/config.toml``
  or ``.ghish.toml``.
* **Branch name**: Local branch names (e.g. ``my-feature``, ``cl/472267``,
  ``change-472267``), resolved by inspecting the branch tip commit's
  ``Change-Id`` or ``branch.<name>.gerrit-change-id`` in Git config.
* **Commit SHA or ref**: Any commit-ish accepted by ``git rev-parse`` (e.g.
  ``1170aeea2``, ``HEAD~1``, ``origin/main``), resolved by reading the commit's
  ``Change-Id`` trailer. All-numeric abbreviated SHAs of 9 or fewer digits are
  treated as change numbers; pass a longer prefix (at least 10 characters).

.. _module-pw_ghish-pr-comparison:

----------------------------------
Comparison with GitHub CLI (gh pr)
----------------------------------
.. list-table::
   :header-rows: 1
   :widths: 25 35 40

   * - Command / Flag
     - Gerrit Behavior in ``pw_ghish``
     - Difference from Upstream ``gh pr``
   * - ``pr create [<commit>]``
     - Pushes ``HEAD`` (or ``<commit>``) to ``refs/for/<base>`` as a **new** CL.
     - Stops if ``Change-Id`` already exists on Gerrit (use ``pr push``).
       Adds ``--bug``, ``--fixed``, ``--stack``, ``--cq``, ``--auto``,
       ``--off-peak``, ``--submit-at``, ``--owner`` / ``--add-owner``,
       ``--add-reviewer``, and ``-o, --push-option``; ``-r`` accepts
       ``@owners``.
   * - ``pr push``
     - Uploads a **new patchset** to an existing Gerrit CL.
     - **Gerrit adaptation** (replaces ``git push``). Queries target branch on
       Gerrit and supports ``-t, --title``, ``-b, --body``,
       ``-F, --body-file``, ``--bug``, ``--fixed``, ``--stack``, ``--cq``,
       ``--auto``, ``--off-peak``, ``--submit-at``, ``--publish``, ``--ready``,
       ``--owner`` / ``--add-owner``, ``--add-reviewer``, and
       ``-o, --push-option``; ``-r`` accepts ``@owners``.
   * - ``pr view [<id>]``
     - Queries Gerrit REST API for change metadata, votes, and ``--comments``.
     - Supports ``<id>/<patchset>`` and shortlinks (``pwrev/``). ``--json``
       adds ``bug`` and ``bugs`` trailer fields; ``state`` reports Gerrit's
       ``NEW`` / ``MERGED`` / ``ABANDONED`` instead of GitHub's
       ``OPEN`` / ``CLOSED`` / ``MERGED``.
   * - ``pr edit [<id>]``
     - Updates reviewers, CCs, assignees, topic, hashtags, and votes via REST.
     - Adds ``--cq``, ``--topic``, ``--remove-topic``, ``--add-hashtag``,
       ``--remove-hashtag``, ``-r, --reviewer``, ``--add-cc``, ``--remove-cc``,
       and ``--owner`` / ``--add-owner``; ``--add-reviewer`` accepts
       ``@owners``. Commit-message flags (``--title``, ``--body``,
       ``--body-file``, ``--bug``, ``--fixed``) are hidden guards that direct
       callers to ``gh pr push``.
   * - ``pr list -a / --assignee``
     - Filters changes by Gerrit ``reviewer:``.
     - Gerrit 3.8+ removed assignees; ``-a`` queries reviewers instead.
   * - ``pr list -l / --label``
     - Filters by Gerrit vote predicate (e.g. ``Code-Review+2``).
     - Queries Gerrit label scores rather than GitHub issue labels.
   * - ``pr review --request-changes``
     - Votes ``Code-Review-1``.
     - In Gerrit, ``-1`` is advisory and does **not** block submission;
       ``Code-Review-2`` is the veto. Also supports ``--cq`` and ``--publish``.
   * - ``pr comment``
     - Posts change-level or inline threaded comments (``--path``, ``--line``).
     - Inline/file comments (``--path``) stage as unpublished server-side drafts
       by default unless ``--publish`` is passed. Adds ``--resolved``,
       ``--draft``, ``--publish``, and ``--delete-draft``.
   * - ``pr ready``
     - Marks a WIP change ready for review, or WIP with ``-u, --undo``.
     - Adds ``-m, --message`` to attach a status note and ``--owner`` /
       ``--add-owner`` or ``-r, --reviewer`` / ``--add-reviewer`` (including
       ``@owners``) to assign reviewers when marking ready.
   * - ``pr merge``
     - Submits the CL directly, via ``--cq`` (``Commit-Queue+2``), via
       ``--auto`` (``Auto-Submit+1``), or on a Gerrit Flow schedule via
       ``--off-peak`` / ``--submit-at``.
     - Does not support ``--squash``, ``--rebase``, or ``--delete-branch``
       (merge strategy is configured on the Gerrit repository).

Several ``pr`` flags intentionally omit single-letter shorthands because
upstream ``gh`` binds those letters to other meanings: ``--auto`` (``-a`` is
``--assignee``), ``--publish`` (``-p`` is ``--project``), ``--force`` on
``checkout`` (``-f`` is ``--fill``), ``--cq`` (``-q`` is ``--jq``), and
``--message`` on ``merge`` (``-m`` is ``--merge``). See
:ref:`module-pw_ghish-flag-compatibility` for the cross-CLI flag compatibility
policy.
