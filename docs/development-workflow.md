# Photo Lab development workflow

A maintainer starts delivery by naming an issue and asking an agent to implement or continue it. This authorizes planning and routine changes in that issue, including commits, pushes, fresh reviews, review fixes, and merges that pass the checks below. The issue defines the outcome. Use a separate PR for each coherent slice, and keep the issue open until all acceptance criteria are met.

| Stage | What to do |
| --- | --- |
| Define and plan | Confirm the outcome and acceptance criteria. Inspect the code and record the implementation and test plan. Ask the maintainer only about material scope changes or decisions reserved in [AGENTS.md](../AGENTS.md). |
| Build and test | Work from current `origin/main` on an issue branch. Run local tests and applicable desktop checks. Publish the changes in a PR linked to the issue. |
| Review and revise | Delegate a read-only review of the exact head and base to a fresh agent or session. Fix blocking findings, push the correction, and repeat the tests and fresh review on the new head. |
| Merge | Use the approved review's head and base with `bin/finish-pr`. It checks that the PR's latest review is Ready for that head and base, waits for CI, checks the current PR identity and successful Photo Lab check, and merges only the reviewed head. |
| Continue | Verify the merge. For a partial PR, leave the issue open and continue with the next in-scope slice. When all criteria pass, close via the final PR and verify the issue state. Update the handoff. |

The agent drives this loop during the task. The repository script handles the GitHub checks and merge. If a required tool or environment is unavailable, record the specific blocker and the current issue, PR, and SHAs so another run can resume. GitHub protections remain in force.

## Switch between coding agents

Open the Photo Lab checkout at its repository root. Read [AGENTS.md](../AGENTS.md) and [HANDOFF.md](HANDOFF.md) before picking up an issue. The project uses these entry points:

| Agent | Repository entry point |
| --- | --- |
| Codex | Reads `AGENTS.md` directly. [Codex instructions](https://learn.chatgpt.com/docs/agent-configuration/agents-md) |
| OpenCode | Reads `AGENTS.md` directly. [OpenCode instructions](https://opencode.ai/docs/instructions/) |
| Claude Code | `CLAUDE.md` imports `AGENTS.md`, including in versions that expect a Claude-specific file. [Claude Code memory](https://code.claude.com/docs/en/memory#share-one-file-with-other-coding-tools) |
| Gemini CLI | `GEMINI.md` imports `AGENTS.md` using a repository-relative path. [Gemini CLI project context](https://geminicli.com/docs/cli/gemini-md/#modularize-context-with-imports) |

An agent picking up a feature should first check the branch, working tree, issue, and PR. Keep a single implementer for each change and give reviewers the commit SHA. Split parallel work by issue and worktree only when the maintainer agrees on ownership and the file or data boundaries. Coordinate overlapping work and apply the reserved decisions in AGENTS.md.

## Start an issue

> Deliver issue <issue URL> through its acceptance criteria. Plan the slices, run tests and independent review, and continue through fixes, pushes, and merges under the Photo Lab issue delivery workflow.

## Build and test

For each new slice, create a branch from the latest `origin/main`. Replace the example name with your issue number and feature.

```sh
git fetch origin main
git switch --no-track -c feature/12-slider-reset origin/main
```

Use the PR template to record what changed and how you verified it. In a draft PR, add `Closes #12` for work that fully resolves issue 12. Add a regular issue link for partial work so GitHub keeps the issue open after merge. GitHub also treats the words "close", "fix", and "resolve" (and their forms) before an issue number anywhere in the PR body as closing keywords, so describe partial work without them, for example "Refs #12"; PR #136 closed #131 by saying it "should resolve #131" once checked.

For a UI change, build and save an offscreen preview, which works on any desktop:

```sh
QT_QPA_PLATFORM=offscreen PHOTOLAB_LOOK_SCREENSHOT=/tmp/photolab.png PHOTOLAB_LOOK_SIZE=1160x760 ./build/photolab
```

The app opens with a temporary catalog, saves the window to `PHOTOLAB_LOOK_SCREENSHOT`, and quits. The other settings are optional: `PHOTOLAB_LOOK_SIZE` is the window's size, `PHOTOLAB_LOOK_KEYS` presses shortcuts first (separated by spaces), and `PHOTOLAB_LOOK_DELAY_MS` waits before the picture (1500 by default). Each also works as `OMARCHY_LOOK_*`, which `omarchy agent look app -- ./build/photolab` sets on Omarchy; the `PHOTOLAB_LOOK_*` one wins when both are set. The picture uses your own interface settings; set `XDG_CONFIG_HOME` to an empty folder for the default theme.

Use the focused tests for changes to culling, compare, or survey. They run the `libraryReview` rows of `build/photolab_ui_tests`, and each opens a temporary catalog with three sample photos. The full suite and CI run these cases as well.

```sh
bin/test-ui culling
bin/test-ui compare --wayland
bin/test-ui survey
bin/test-ui all --wayland
```

Each build records its commit, with `-dirty` when tracked files have uncommitted changes. `photolab --version` prints the version, commit, catalog schema, and Exiv2 version, and `photolab --version --json` gives the same fields as `version`, `commit`, `catalogVersion`, and `exiv2`. `photolab catalog-version` prints only the schema.

When the feature needs hands-on testing, use `bin/deploy-local` to build the current worktree, report the commit and whether it contains working-tree changes, install it under `~/.local`, and point the desktop entry at the installed executable. If Photo Lab is running, the command closes its window on Hyprland; on any other desktop it asks you to close it, and waits up to five minutes. It never kills the app, which would skip a save prompt or a scheduled backup. Then it installs and reopens the new build. If the app has an unresolved save prompt, deployment stops before replacing the build. When the installed build can upgrade the catalog schema, the command saves and verifies a SQLite snapshot of each catalog it would upgrade before installation, beside that catalog as `pre-v<schema>-<name>-*.sqlite3`: the current and recent catalogs named in `$XDG_CONFIG_HOME/photolab/catalogs.json` (by default `~/.config`) and the default catalog, each once by its resolved path, skipping any that no longer exist. An older build is rejected if the catalog already uses a newer schema. At the end it prints the deployed commit and catalog schema.

Before building, the command reads the installed build's commit with `photolab --version --json` and refuses to replace it when:

- the installed commit is not contained in the commit being deployed, so the install would go back to an older or diverged build, or this repository does not have the installed commit;
- the installed commit is on `origin/main` but the commit being deployed is not. The command fetches `origin/main` first and uses the last fetched copy when offline.

An installed build that does not report a commit predates this check and is treated as older. Pass `--allow-older` to replace a newer build on purpose, for example to try a feature branch.

```sh
bin/deploy-local
bin/deploy-local --no-reopen
bin/deploy-local --stage /tmp/photolab-stage
bin/deploy-local --allow-older
```

Deployment uses Python 3 with SQLite support. It works on any Linux desktop: `hyprctl` is used only inside a Hyprland session, and Photo Lab is reopened through the user systemd session, or directly where there is no `systemd-run`. Staging writes only to the supplied installation prefix and leaves the live app and catalog alone; the commit check applies to the staged executable.

## Hand off to a fresh reviewer

Open a new conversation in the Photo Lab workspace and provide the issue link, PR link, and review prompt.

> Review <PR URL> against its base and the approved plan on <issue URL>. Inspect the diff yourself and use the local tests and GitHub check results as evidence. Report findings in severity order with file and line references, note any verification gaps, and give a verdict of Ready or Changes requested. Include the commit SHA you reviewed. Leave implementation changes to the build session.

Record the review as a comment on the PR, in the form under [Merge the reviewed PR](#merge-the-reviewed-pr); `bin/finish-pr` doesn't merge without it. If changes are requested, fix them, push, and repeat testing and fresh review for the updated commit. If the PR head or base changes before the merge request, review the current diff again.

## Merge the reviewed PR

Use `bin/pr-status [PR_NUMBER]` to see the issue references, PR head, live base, CI results, and merge state from GitHub. It also shows the verdict of the latest review comment and the head and base from the latest Ready review. Record a review as a PR comment that starts with a heading ending in the verdict and states both full SHAs directly below it:

```markdown
## Fresh AI review — Ready

Head `REVIEWED_HEAD_SHA`, base `REVIEWED_BASE_SHA`. CI passes.
```

The SHAs can also stand on two lines, with the base directly under the head:

```markdown
- Head: `REVIEWED_HEAD_SHA`
- Base: `REVIEWED_BASE_SHA`
```

Use `## Fresh AI review — Changes requested` for the other verdict, and a heading such as `## Re-review after the CI failure — Ready` for a repeat review. Any other verdict, such as `Not ready`, is treated as not Ready.

`bin/finish-pr` reads the form strictly, because it decides about a merge:

- The heading comes first in the comment, and the SHAs are the first thing below it, as in the two examples. A list marker or bold is fine; an indent, or other words before, between, or right after them, is not. A remark can follow after a full stop, comma, or bracket.
- The head and base are the only full SHAs in the comment. Any other run of 40 or more hexadecimal characters stops the merge, also in a link, and so does naming the two the other way round. Shorten the SHA of any other commit.
- The heading has one dash or colon, directly before the verdict, and otherwise only plain words. `Changes requested — Ready` stops the merge.
- A Ready review has no other heading with "review" or a verdict in it, whatever it says. That includes a line such as `Re-review of the fix: Blocked` without heading marks. Headings such as `Findings`, `Checked`, and `Not checked` are fine.
- A Ready review that says "changes requested" or "not ready" anywhere stops the merge, also when it means an earlier review. Word that differently, for example "the earlier findings are fixed". This is only a safety net: a script can't fully understand prose, so the author must not contradict the heading in the text.
- The same wording in a newer comment of its own, such as `## Blocked`, stops the merge too, so that an older Ready review can't decide. Comments without a review or verdict in them, such as CI or screenshot notes, don't matter.
- Quotes and code fences are no exception: they can't state the SHAs, and what they say can stop the merge.

When it stops for one of these, record the review again in a new comment.

`bin/pr-status` only shows what it finds, so it is less strict: it also reads SHAs further down or inside a sentence, and shows the last pair. It reads a review heading further down in the comment too, and a line that starts with the older `Fresh review approved head SHA against live base SHA`, with each SHA in backticks. So it can show a review as Ready that `bin/finish-pr` doesn't accept. It ignores code fences.

Anyone can comment on a public repository, so a review counts only when the comment's author has write access: GitHub's `authorAssociation` is `OWNER`, `MEMBER`, or `COLLABORATOR`. Both scripts ignore any other review and say so. Comments by the OpenBot app never count. Only PR comments are read, not reviews submitted with GitHub's own review form.

To compare other SHAs with the current head and base, pass both in full with `bin/pr-status PR_NUMBER REVIEWED_HEAD_SHA REVIEWED_BASE_SHA`. The status command only reads GitHub. Use `bin/finish-pr` for the actual merge check.

Run this after local verification, a Ready verdict, and resolution of any material verification gaps. Use the full SHAs from the independent review.

```sh
bin/finish-pr PR_NUMBER REVIEWED_HEAD_SHA REVIEWED_BASE_SHA --merge
```

The command stops, changes nothing, and says why when:

- no review is recorded on the PR;
- the latest review isn't Ready, even when an older one is;
- the latest review, or a comment that looks like one, isn't in the form above;
- the latest review is Ready, but for another head or base than the ones given, or without both full SHAs.

It checks the review before it waits for CI and again just before it merges, so a review that arrives during the wait still counts. For a draft, it also checks between marking the PR ready and merging; a stop there leaves the PR marked ready.

Omit `--merge` to run the same checks without changing the PR. The PR branch must contain the reviewed `main`. CI tests the branch merged with `main` as it was when the run started, so a branch that is behind could merge a combination CI never tested. When `main` moves, merge or rebase it into the branch, wait for CI, and review the new head. The command uses the installed, authenticated GitHub CLI and `jq`. If tests fail, fix and push the issue branch. If review or GitHub checks report an unexpected head or base, review the current diff again. The command checks the repository's Photo Lab build result and passes the reviewed head as GitHub’s merge condition. GitHub applies its branch protections to the base. If main advances after the final check, the command reports the different integration base after merge and requires a fresh review of the resulting commit before continuing.

## Hand off or checkpoint

Before switching agents, update [HANDOFF.md](HANDOFF.md) with the current branch and SHA, the issue and PR, what changed, what remains, and test evidence. Identify uncommitted work and its owner. Use `git status`, `git diff`, and `git diff --cached` to inspect the checkpoint. Stage only files in the issue scope, use focused imperative commits, and push the task branch under the issue authorization. Share the resulting SHA after publishing.

## Close the loop

GitHub Issues is the task tracker. An open issue holds the definition, plan, and linked PR. A closed issue points to the merged change or records why the work stopped. Project memory holds decisions that future sessions should carry forward, such as an export format constraint or a new architectural boundary. Record those decisions after merge and link to the PR that established them.
