# Working on Photo Lab

Follow the seven stages in [the development workflow](docs/development-workflow.md). Read [project memory](docs/project-memory.md) before planning and use [the architecture guide](docs/architecture.md) to find the right module.

- In a planning session, turn the issue into a proposed implementation and test plan. Wait for the maintainer to approve the plan before building.
- In a build session, work on a feature branch from current `origin/main`. Run `bin/test` and include the results in the pull request.
- In a fresh review session, compare the pull request with its base and check the issue, acceptance criteria, test evidence, and regressions. Report findings against the reviewed commit before making any edits.
- The maintainer approves and merges. After merge, update the issue status and record any durable decisions in project memory.
