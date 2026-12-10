# Working on Photo Lab

This is the authoritative repository instruction file for Codex, OpenCode, Claude Code, Gemini CLI, and other coding agents. Keep provider-specific files as imports of this file.

## Start a session

- Read [HANDOFF.md](docs/HANDOFF.md), [project memory](docs/project-memory.md), and the linked issue, approved plan, and PR. Check the relevant module in the [architecture guide](docs/architecture.md).
- Run `git status --short --branch` and `git worktree list`. Inspect any staged and unstaged diffs before editing. Verify the current target branch and PR head with GitHub when available. Record anything still unverified.
- Continue the existing branch for the same task when its ownership is clear. Check the issue, PR, and handoff for someone already implementing it. Coordinate ownership and scope with the maintainer before writing to an overlapping area. Keep reviewers read-only. Use separate branches and worktrees for approved parallel implementation slices, with one writer per slice.
- Preserve existing work. Ask the maintainer about unexplained or overlapping changes before modifying them. Keep contradictory architecture proposals in the approved plan or decision record for resolution.

## Issue delivery

A maintainer request to implement or continue a named GitHub issue authorizes delivery within its agreed outcome and acceptance criteria. Continue through planning, implementation, testing, fresh review, publication, and merge in the same task. Use that authorization for the issue's follow-up slices and review fixes. Keep unrelated issues and worktree changes outside the task.

1. **Define and plan.** Confirm the issue and its acceptance criteria. Inspect the existing code and record a testable plan for each slice in the issue, PR, or handoff. Ask before expanding the outcome or making a decision reserved under Preserve user work.
2. **Build and publish.** Start new branches from current `origin/main`. Commit focused changes, push the issue branch, and open or update a PR. Keep a single writer per slice and use normal pushes for review fixes.
3. **Test.** Run `bin/test` for application changes. Record relevant desktop or manual checks and confirm GitHub Actions passed for the exact PR head.
4. **Review.** Delegate a read-only review of the exact head and base to a fresh agent or session. Record findings, verification gaps, verdict, and both SHAs. Fix blocking findings, rerun tests, and repeat review on the new head. Continue this loop without a new maintainer approval for routine fixes, commits, or pushes.
5. **Merge and verify.** When the fresh review is ready and the acceptance checks pass, use `bin/finish-pr PR REVIEWED_HEAD REVIEWED_BASE --merge`. Verify the merge and its effect on the issue. Use a closing keyword only when the PR resolves the entire issue. Continue with the next in-scope slice while the issue remains open.
6. **Document.** Update [HANDOFF.md](docs/HANDOFF.md) at a significant checkpoint and before switching agents. Record issues and PRs, reviewed commits, verification, blockers, and the next action. Record durable decisions in project memory.

Pause for a material acceptance gap, unresolved external blocker, or a reserved decision. Permission controls and GitHub branch protections still apply. See the [delivery workflow](docs/development-workflow.md).

## Preserve user work

- Keep edits separate from original photos. Protect catalogs, original files, and existing export destinations.
- Keep provider choice, credentials, and tool permissions local to the operator. Use temporary folders and sample images for development and verification.
- Get approval before changes to the catalog schema, compatibility guarantees, or major module boundaries. Get approval before migrations affecting user data, changes to credentials or permissions, or destructive or history-rewriting actions. Update the shared documentation after the decision instead of recording competing provider-specific rules.
