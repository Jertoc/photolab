# Photo Lab development workflow

Work from one GitHub issue and one pull request per change. The issue holds the feature definition and can link to the approved plan. The plan may stay in the session if the maintainer prefers. The pull request holds the code, test evidence, and review. Use the seven stages below to hand work from one session to the next.

| Stage | Who | What to do |
| --- | --- | --- |
| 01 **Define** | Maintainer | Open a Feature request. Describe the user outcome and write observable acceptance criteria. |
| 02 **Plan** | AI, then maintainer | Inspect the current code, propose an implementation and test plan, and record the plan in the issue or the agreed handoff location. The maintainer approves it before implementation. |
| 03 **Build** | Implementation agent | Start from current `origin/main` on a separate branch. Implement the approved scope and, once authorized to publish, open a draft PR linked to the issue. |
| 04 **Test** | Implementation agent and CI | Run `bin/test` locally. GitHub Actions installs Arch dependencies and runs `bin/test` on the PR. Record a manual check for visible behavior when appropriate. |
| 05 **Review** | Fresh AI session | Start a new conversation with the issue and PR links. Review the diff for correctness, regressions, architectural fit, and missing tests. Record findings and the reviewed commit SHA in the PR. |
| 06 **Approve** | Maintainer | Check the changed behavior, CI result, and review. Merge once the acceptance criteria are met and blocking findings are resolved. |
| 07 **Document** | Maintainer or agent | Confirm the issue is closed and linked to the merged PR. Update the handoff. Record any durable change in [project memory](project-memory.md). Update the README or architecture guide if the feature changes how the app is used or extended. |

## Switch between coding agents

Open the Photo Lab checkout at its repository root. Read [AGENTS.md](../AGENTS.md) and [HANDOFF.md](HANDOFF.md) before picking up an issue. The project uses these entry points:

| Agent | Repository entry point |
| --- | --- |
| Codex | Reads `AGENTS.md` directly. [Codex instructions](https://learn.chatgpt.com/docs/agent-configuration/agents-md) |
| OpenCode | Reads `AGENTS.md` directly. [OpenCode instructions](https://opencode.ai/docs/instructions/) |
| Claude Code | `CLAUDE.md` imports `AGENTS.md`, including in versions that expect a Claude-specific file. [Claude Code memory](https://code.claude.com/docs/en/memory#share-one-file-with-other-coding-tools) |
| Gemini CLI | `GEMINI.md` imports `AGENTS.md` using a repository-relative path. [Gemini CLI project context](https://geminicli.com/docs/cli/gemini-md/#modularize-context-with-imports) |

An agent picking up a feature should first check the branch, working tree, issue, and PR. Keep a single implementer for each change and give reviewers the commit SHA. Split parallel work by issue and worktree only when the maintainer agrees on ownership and the file or data boundaries. Agree on any shared schema, interface, or workflow changes before either branch implements them.

## Start the plan

Open a planning session with this prompt and replace the placeholder with the issue number or URL.

> Read issue <issue> and Photo Lab’s architecture and project memory. Propose an implementation plan that names the modules to change, states how the acceptance criteria will be tested, and calls out any scope decision I need to make. Wait for me to approve the plan before editing code.

## Build and test

After approval, create a branch from the latest `origin/main`. Replace the example name with your issue number and feature.

```sh
git fetch origin main
git switch --no-track -c feature/12-slider-reset origin/main
```

Use the PR template to record what changed and how you verified it. In a draft PR, add `Closes #12` for work that fully resolves issue 12. Add a regular issue link for partial work so GitHub keeps the issue open after merge.

For a UI change, build and run an offscreen preview with `omarchy agent look app -- ./build/photolab`. When the feature needs hands-on testing, install the build locally with `cmake --install build --prefix ~/.local` and reopen Photo Lab from the launcher.

## Hand off to a fresh reviewer

Open a new conversation in the Photo Lab workspace and provide the issue link, PR link, and review prompt.

> Review <PR URL> against its base and the approved plan on <issue URL>. Inspect the diff yourself and use the local tests and GitHub check results as evidence. Report findings in severity order with file and line references, note any verification gaps, and give a verdict of Ready or Changes requested. Include the commit SHA you reviewed. Leave implementation changes to the build session.

Record the review on the PR. If changes are requested, return to Build, rerun the relevant tests, and get a fresh review of the updated commit before approval.

## Hand off or checkpoint

Before switching agents, update [HANDOFF.md](HANDOFF.md) with the current branch and SHA, the issue and PR, what changed, what remains, and test evidence. Identify uncommitted work and its owner. Use `git status`, `git diff`, and `git diff --cached` to inspect the checkpoint. Stage only explicitly reviewed files after approval, use a focused imperative commit, and push the task branch only with the maintainer’s approval for that work. Share the resulting SHA after publishing.

## Close the loop

GitHub Issues is the task tracker. An open issue holds the definition, plan, and linked PR. A closed issue points to the merged change or records why the work stopped. Project memory holds decisions that future sessions should carry forward, such as an export format constraint or a new architectural boundary. Record those decisions after merge and link to the PR that established them.
