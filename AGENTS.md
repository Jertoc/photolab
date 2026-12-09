# Working on Photo Lab

This is the authoritative repository instruction file for Codex, OpenCode, Claude Code, Gemini CLI, and other coding agents. Keep provider-specific files as imports of this file.

## Start a session

- Read [HANDOFF.md](docs/HANDOFF.md), [project memory](docs/project-memory.md), and the linked issue, approved plan, and PR. Check the relevant module in the [architecture guide](docs/architecture.md).
- Run `git status --short --branch` and `git worktree list`. Inspect any staged and unstaged diffs before editing. Verify the current target branch and PR head with GitHub when available. Record anything still unverified.
- Continue the existing branch for the same task when its ownership is clear. Check the issue, PR, and handoff for someone already implementing it. Coordinate ownership and scope with the maintainer before writing to an overlapping area. Keep reviewers read-only. Use separate branches and worktrees for approved parallel implementation slices, with one writer per slice.
- Preserve existing work. Ask the maintainer about unexplained or overlapping changes before modifying them. Keep contradictory architecture proposals in the approved plan or decision record for resolution.

## Feature workflow

1. **Define.** Confirm the issue, user outcome, and acceptance criteria.
2. **Plan.** Inspect the implementation and propose scope, tests, and architecture decisions. Wait for the maintainer’s approval before building.
3. **Build.** Use a short-lived feature or fix branch from current `origin/main` for new work. Keep each commit focused and use an imperative message. Get the maintainer’s approval for the current commit or push before doing it. Treat staged and unstaged changes as separate parts of the checkout.
4. **Test.** Run `bin/test` for application changes and verify GitHub Actions for the exact PR head. Record repro steps, test results, and manual checks where relevant.
5. **Review.** Have a fresh session compare the exact PR commit with its base, the approved plan, and the acceptance criteria. Record findings, verification gaps, verdict, and reviewed SHA. Route fixes through Build, rerun tests, and re-review material changes.
6. **Approve.** The maintainer decides whether to merge. Leave issue closure and further major features to the agreed checkpoint.
7. **Document.** Update [HANDOFF.md](docs/HANDOFF.md) after significant development, review, or recovery work and before switching agents. Record branch and SHA, issue and PR, completed and pending work, uncommitted changes, verification, blockers, and the next action. After a merge, reconcile GitHub issue status and update project memory for durable decisions.

See the [development workflow](docs/development-workflow.md) for the branch, test, and handoff examples.

## Preserve user work

- Keep edits separate from original photos. Protect catalogs, original files, and existing export destinations.
- Keep provider choice, credentials, and tool permissions local to the operator. Use temporary folders and sample images for development and verification.
- Get approval before implementing changes to the catalog schema, compatibility guarantees, module boundaries, or other architectural decisions. Update the shared documentation after the decision instead of recording competing provider-specific rules.
