"""How bin/pr-status reads review comments on a PR.

Each case feeds `gh pr view` JSON through PHOTOLAB_PR_STATUS_FIXTURE, so no
network or GitHub login is needed.
"""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
HEAD = "1" * 40
BASE = "2" * 40
OLD_HEAD = "3" * 40
OLD_BASE = "4" * 40
# https://github.com/Jertoc/photolab/pull/322#issuecomment-7988631233, as recorded.
REAL_REVIEW = (ROOT / "tests/fixtures/review_comment_322.md").read_text()
REAL_HEAD = "3ca6ce7d59230d1cfcf58648731d344bff37d6af"
REAL_BASE = "09f0a72dd17229ece71ff3fbd310cfc48d6ec649"


def pr(comments, head=HEAD, state="OPEN", association="OWNER"):
    return {
        "number": 7, "url": "https://example.invalid/pull/7", "body": "Part of #5.",
        "state": state, "isDraft": False, "mergeable": "MERGEABLE",
        "mergeStateStatus": "CLEAN", "mergeCommit": None, "headRefOid": head,
        "baseRefName": "main", "closingIssuesReferences": [],
        "statusCheckRollup": [{"name": "Build and test", "conclusion": "SUCCESS"}],
        "comments": [{"author": {"login": "reviewer"}, "authorAssociation": association, "body": body}
                     for body in comments],
        "liveBase": BASE,
    }


class PrStatusReviewTests(unittest.TestCase):
    def status(self, details, *args, script=ROOT / "bin/pr-status"):
        with tempfile.NamedTemporaryFile("w", suffix=".json", delete=False) as fixture:
            json.dump(details, fixture)
        self.addCleanup(os.unlink, fixture.name)
        result = subprocess.run(
            [str(script), "7", *args],
            env={**os.environ, "PHOTOLAB_PR_STATUS_FIXTURE": fixture.name},
            capture_output=True, text=True, check=True)
        return dict(line.split(": ", 1) for line in result.stdout.splitlines() if ": " in line)

    def test_fresh_review_heading_and_shas(self):
        out = self.status(pr([f"## Fresh AI review — Ready\n\nHead `{HEAD}`, base `{BASE}` (compare: ahead)."]))
        self.assertEqual(out["Review verdict"], "Ready (latest review comment)")
        self.assertEqual(out["Reviewed head"], HEAD)
        self.assertEqual(out["Reviewed base"], BASE)
        self.assertEqual(out["Review"], "matches current head and base")

    def test_final_head_wins_over_earlier_reviewed_commit(self):
        body = (f"## Fresh AI review — Ready\n\nReviewed `{'5' * 40}` on base `3b264b0`. "
                f"After merging main, I re-checked head `{OLD_HEAD}` on base `{OLD_BASE}`: ok.\n"
                f"Later re-checked head `{HEAD}`, base `{BASE}`.")
        out = self.status(pr([body]))
        self.assertEqual((out["Reviewed head"], out["Reviewed base"]), (HEAD, BASE))

    def test_last_ready_comment_wins(self):
        out = self.status(pr([
            f"## Fresh AI review — Ready\n\nHead `{OLD_HEAD}`, base `{OLD_BASE}`.",
            "Thanks, merging after CI.",
            f"## Re-review after the CI failure — Ready\n\nHead `{HEAD}`, base `{BASE}`. "
            f"Earlier review at `{OLD_HEAD[:7]}` still holds.",
        ]))
        self.assertEqual((out["Reviewed head"], out["Reviewed base"]), (HEAD, BASE))

    def test_changes_requested_after_ready(self):
        out = self.status(pr([
            f"## Fresh AI review — Ready\n\nHead `{OLD_HEAD}`, base `{BASE}`.",
            f"## Re-review — Changes requested\n\nHead `{HEAD}`, base `{BASE}`.",
        ]))
        self.assertEqual(out["Review verdict"], "Changes requested (latest review comment)")
        self.assertEqual(out["Reviewed head"], OLD_HEAD)
        self.assertEqual(out["Review"], "the latest review is not Ready")

    def test_changes_requested_only(self):
        out = self.status(pr([f"## Fresh AI review — Changes requested\n\nHead `{HEAD}`, base `{BASE}`."]))
        self.assertEqual(out["Review verdict"], "Changes requested (latest review comment)")
        self.assertEqual(out["Reviewed head/base"], "no Ready review recorded")

    def test_not_ready_heading_is_not_ready(self):
        for heading in ["## Fresh AI review — Not ready", "## Fresh AI review — Not Ready — blocking findings",
                        "## Fresh AI review - not-ready", "## Fresh AI review — Ready?"]:
            with self.subTest(heading=heading):
                out = self.status(pr([f"{heading}\n\nHead `{HEAD}`, base `{BASE}`."]))
                self.assertEqual(out["Review verdict"], "Not Ready (unrecognized verdict) (latest review comment)")
                self.assertEqual(out["Reviewed head/base"], "no Ready review recorded")
                self.assertNotIn("Review", out)

    def test_not_ready_after_ready_blocks_match(self):
        out = self.status(pr([
            f"## Fresh AI review — Ready\n\nHead `{HEAD}`, base `{BASE}`.",
            f"## Re-review — Not ready\n\nHead `{HEAD}`, base `{BASE}`.",
        ]))
        self.assertEqual(out["Review"], "the latest review is not Ready")

    def test_ready_heading_variants(self):
        for heading in ["## Fresh AI review: Ready", "## Fresh AI review – **Ready**", "### Re-review - ready"]:
            with self.subTest(heading=heading):
                out = self.status(pr([f"{heading}\n\nHead `{HEAD}`, base `{BASE}`."]))
                self.assertEqual(out["Review"], "matches current head and base")

    def test_ready_without_shas_never_matches(self):
        out = self.status(pr([
            f"## Fresh AI review — Ready\n\nHead `{HEAD}`, base `{BASE}`.",
            f"## Re-review — Changes requested\n\nHead `{HEAD}`, base `{BASE}`.",
            "## Re-review — Ready\n\nFixed at `1234567`.",
        ]))
        self.assertEqual(out["Review verdict"], "Ready (latest review comment)")
        self.assertEqual(out["Reviewed head/base"], "the last Ready review records no full head and base SHAs")
        self.assertEqual(out["Review"], "SHAs not recorded; cannot match the current head and base")

    def test_only_first_heading_sets_verdict(self):
        body = f"## Fresh AI review — Changes requested\n\nHead `{HEAD}`, base `{BASE}`.\n\n### Earlier review — Ready\n"
        out = self.status(pr([body]))
        self.assertEqual(out["Review verdict"], "Changes requested (latest review comment)")
        self.assertEqual(out["Reviewed head/base"], "no Ready review recorded")

    def test_negated_old_format_is_not_ready(self):
        out = self.status(pr([f"I have not approved head `{HEAD}` against base `{BASE}`.",
                              f"Note: fresh review approved head `{HEAD}` against live base `{BASE}` is pending."]))
        self.assertEqual(out["Review verdict"], "no review comment recognized")

    def test_quoted_old_format_counts(self):
        out = self.status(pr([f"> Fresh review approved head `{HEAD}` against live base `{BASE}`."]))
        self.assertEqual(out["Review"], "matches current head and base")

    def test_review_must_be_a_whole_word(self):
        out = self.status(pr([f"## Preview — Ready\n\nHead `{HEAD}`, base `{BASE}`."]))
        self.assertEqual(out["Review verdict"], "no review comment recognized")

    def test_fenced_heading_is_ignored(self):
        body = (f"Template for reviewers:\n\n```markdown\n## Fresh AI review — Ready\n\n"
                f"Head `{HEAD}`, base `{BASE}`.\n```\n")
        out = self.status(pr([body]))
        self.assertEqual(out["Review verdict"], "no review comment recognized")
        fenced_then_real = (f"```\n## Fresh AI review — Ready\nHead `{HEAD}`, base `{BASE}`.\n```\n"
                            f"## Fresh AI review — Changes requested\n\nHead `{HEAD}`, base `{BASE}`.")
        out = self.status(pr([fenced_then_real]))
        self.assertEqual(out["Review verdict"], "Changes requested (latest review comment)")

    def test_tilde_fences_and_indented_headings(self):
        ready = f"## Fresh AI review — Ready\n\nHead `{HEAD}`, base `{BASE}`."
        out = self.status(pr([f"~~~markdown\n{ready}\n~~~"]))
        self.assertEqual(out["Review verdict"], "no review comment recognized")
        out = self.status(pr([ready, "  ## Fresh AI review — Changes requested"]))
        self.assertEqual(out["Review verdict"], "Changes requested (latest review comment)")

    def test_runs_through_a_symlink(self):
        with tempfile.TemporaryDirectory() as folder:
            link = Path(folder) / "pr-status"
            link.symlink_to(ROOT / "bin/pr-status")
            self.assertEqual(self.status(pr([]), script=link)["PR head"], HEAD)

    def test_old_one_line_format(self):
        out = self.status(pr([f"Fresh review approved head `{HEAD}` against live base `{BASE}`."]))
        self.assertEqual(out["Review verdict"], "Ready (latest review comment)")
        self.assertEqual(out["Review"], "matches current head and base")

    def test_changed_head_is_reported(self):
        out = self.status(pr([f"## Fresh AI review — Ready\n\nHead `{OLD_HEAD}`, base `{BASE}`."]))
        self.assertEqual(out["Review"], "head or base changed")

    def test_no_review(self):
        out = self.status(pr(["Looks fine to me."]))
        self.assertEqual(out["Review verdict"], "no review comment recognized")
        self.assertEqual(out["Reviewed head/base"], "no Ready review recorded")

    def test_real_review_with_shas_on_separate_lines(self):
        for body in [REAL_REVIEW, REAL_REVIEW.replace("\n", "\r\n")]:
            out = self.status({**pr([body], head=REAL_HEAD), "liveBase": REAL_BASE})
            self.assertEqual(out["Review verdict"], "Ready (latest review comment)")
            self.assertEqual((out["Reviewed head"], out["Reviewed base"]), (REAL_HEAD, REAL_BASE))
            self.assertEqual(out["Review"], "matches current head and base")

    def test_separate_line_variants(self):
        for shas in [f"Head: `{HEAD}`\nBase: `{BASE}`", f"* head: `{HEAD}`\n* base: `{BASE}` (live `main`)",
                     f"- **Head:** `{HEAD}`\n- **Base:** `{BASE}`", f"- **Head**: `{HEAD}`\n- **Base**: `{BASE}`"]:
            with self.subTest(shas=shas):
                out = self.status(pr([f"## Fresh AI review — Ready\n\n{shas}\n"]))
                self.assertEqual(out["Review"], "matches current head and base")

    def test_last_pair_wins_in_either_form(self):
        old, new = (OLD_HEAD, OLD_BASE), (HEAD, BASE)
        line, lines = "Head `{}`, base `{}`.", "- Head: `{}`\n- Base: `{}`"
        for first, last in [(line, lines), (lines, line), (lines, lines), (line, line)]:
            with self.subTest(first=first, last=last):
                out = self.status(pr([
                    f"## Fresh AI review — Ready\n\n{first.format(*old)}\n\nThen:\n\n{last.format(*new)}"]))
                self.assertEqual((out["Reviewed head"], out["Reviewed base"]), new)

    def test_unrelated_head_and_base_are_not_combined(self):
        for shas in [
                f"- Head: `{HEAD}`\n- Checked: the diff\n- Base: `{BASE}`",
                f"- Head: `{HEAD}`\n\nEarlier review:\n- Base: `{BASE}`",
                f"- Head: `{HEAD}`\n```\ncode\n```\n- Base: `{BASE}`",
                f"- Base: `{BASE}`\n- Head: `{HEAD}`",
                f"- Previous head: `{HEAD}`\n- Base: `{BASE}`",
                f"- Head: `{HEAD}`\n- Previous base: `{BASE}`",
                f"- Head: `{HEAD}`, before that `{OLD_HEAD}`\n- Base: `{BASE}`",
                f"- Head: `{HEAD}`\n- Base: `{BASE[:7]}`",
                f"- Head: `{HEAD[:7]}`\n- Base: `{BASE}`",
                f"- Head: `{HEAD}0`\n- Base: `{BASE}`",
                f"I read head `{HEAD}`.\n\nThe earlier review used base `{BASE}`.",
                f"```\n- Head: `{HEAD}`\n- Base: `{BASE}`\n```"]:
            with self.subTest(shas=shas):
                out = self.status(pr([f"## Fresh AI review — Ready\n\n{shas}\n"]))
                self.assertEqual(out["Reviewed head/base"], "the last Ready review records no full head and base SHAs")

    def test_only_accounts_with_write_access_review(self):
        ready = f"## Fresh AI review — Ready\n\nHead `{HEAD}`, base `{BASE}`."
        for association in ["OWNER", "MEMBER", "COLLABORATOR"]:
            with self.subTest(association=association):
                out = self.status(pr([ready], association=association))
                self.assertEqual(out["Review"], "matches current head and base")
                self.assertNotIn("Ignored reviews, no write access", out)
        for association in ["CONTRIBUTOR", "FIRST_TIME_CONTRIBUTOR", "NONE", None]:
            with self.subTest(association=association):
                out = self.status(pr([ready], association=association))
                self.assertEqual(out["Review verdict"], "no review comment recognized")
                self.assertEqual(out["Ignored reviews, no write access"], "reviewer")

    def test_provided_shas_override_comments(self):
        out = self.status(pr([f"## Fresh AI review — Changes requested\n\nHead `{OLD_HEAD}`, base `{BASE}`."]),
                          HEAD, BASE)
        self.assertEqual(out["Review"], "matches current head and base")


if __name__ == "__main__":
    unittest.main()
