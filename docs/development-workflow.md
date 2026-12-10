# Photo Lab development workflow

A maintainer starts delivery by naming an issue and asking an agent to implement or continue it. This authorizes planning and routine changes in that issue, including commits, pushes, fresh reviews, review fixes, and merges that pass the checks below. The issue defines the outcome. Use a separate PR for each coherent slice, and keep the issue open until all acceptance criteria are met.

| Stage | What to do |
| --- | --- |
| Define and plan | Confirm the outcome and acceptance criteria. Inspect the code and record the implementation and test plan. Ask the maintainer only about material scope changes or decisions reserved in [AGENTS.md](../AGENTS.md). |
| Build and test | Work from current `origin/main` on an issue branch. Run local tests and applicable desktop checks. Publish the changes in a PR linked to the issue. |
| Review and revise | Delegate a read-only review of the exact head and base to a fresh agent or session. Fix blocking findings, push the correction, and repeat the tests and fresh review on the new head. |
| Merge | Use the approved review's head and base with `bin/finish-pr`. It waits for CI, checks the current PR identity and successful Photo Lab check, and merges only the reviewed head. |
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

Use the PR template to record what changed and how you verified it. In a draft PR, add `Closes #12` for work that fully resolves issue 12. Add a regular issue link for partial work so GitHub keeps the issue open after merge.

For a UI change, build and run an offscreen preview with `omarchy agent look app -- ./build/photolab`. When the feature needs hands-on testing, install the build locally with `cmake --install build --prefix ~/.local` and reopen Photo Lab from the launcher.

## Hand off to a fresh reviewer

Open a new conversation in the Photo Lab workspace and provide the issue link, PR link, and review prompt.

> Review <PR URL> against its base and the approved plan on <issue URL>. Inspect the diff yourself and use the local tests and GitHub check results as evidence. Report findings in severity order with file and line references, note any verification gaps, and give a verdict of Ready or Changes requested. Include the commit SHA you reviewed. Leave implementation changes to the build session.

Record the review on the PR or in the handoff. If changes are requested, fix them, push, and repeat testing and fresh review for the updated commit. If the PR head or base changes before the merge request, review the current diff again.

## Merge the reviewed PR

Run this after local verification, a Ready verdict, and resolution of any material verification gaps. Use the full SHAs from the independent review.

```sh
bin/finish-pr PR_NUMBER REVIEWED_HEAD_SHA REVIEWED_BASE_SHA --merge
```

Omit `--merge` to check without changing the PR. The PR branch must contain the reviewed `main`. CI tests the branch merged with `main` as it was when the run started, so a branch that is behind could merge a combination CI never tested. When `main` moves, merge or rebase it into the branch, wait for CI, and review the new head. The command uses the installed, authenticated GitHub CLI and `jq`. If tests fail, fix and push the issue branch. If review or GitHub checks report an unexpected head or base, review the current diff again. The command checks the repository's Photo Lab build result and passes the reviewed head as GitHub’s merge condition. GitHub applies its branch protections to the base. If main advances after the final check, the command reports the different integration base after merge and requires a fresh review of the resulting commit before continuing.

## Hand off or checkpoint

Before switching agents, update [HANDOFF.md](HANDOFF.md) with the current branch and SHA, the issue and PR, what changed, what remains, and test evidence. Identify uncommitted work and its owner. Use `git status`, `git diff`, and `git diff --cached` to inspect the checkpoint. Stage only files in the issue scope, use focused imperative commits, and push the task branch under the issue authorization. Share the resulting SHA after publishing.

## Close the loop

GitHub Issues is the task tracker. An open issue holds the definition, plan, and linked PR. A closed issue points to the merged change or records why the work stopped. Project memory holds decisions that future sessions should carry forward, such as an export format constraint or a new architectural boundary. Record those decisions after merge and link to the PR that established them.
