"""When bin/finish-pr merges a PR, and when it stops.

Each case runs the real script with a fake `gh` first on PATH. The fake answers
from a JSON file, records every call, and can change the PR when CI finishes or
the PR is marked ready, so no network or GitHub login is needed.
"""
from concurrent.futures import ThreadPoolExecutor
import itertools
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
HEAD = "1" * 40
BASE = "2" * 40
OTHER = "3" * 40
MERGE = "4" * 40
# https://github.com/Jertoc/photolab/pull/322#issuecomment-7988631233, as recorded.
REAL_REVIEW = (ROOT / "tests/fixtures/review_comment_322.md").read_text()
REAL_HEAD = "3ca6ce7d59230d1cfcf58648731d344bff37d6af"
REAL_BASE = "09f0a72dd17229ece71ff3fbd310cfc48d6ec649"

# -I and -S only make Python start faster.
FAKE_GH = f"#!{sys.executable} -IS" + r'''
import json, os, sys
from pathlib import Path

home = Path(os.environ["FAKE_GH"])
state = json.loads((home / "state.json").read_text())
args = sys.argv[1:]
with (home / "calls").open("a") as calls:
    calls.write(" ".join(args) + "\n")

def option(name):
    return args[args.index(name) + 1] if name in args else None

def reply(value):
    text = json.dumps(value)
    if option("--jq"):
        import subprocess
        text = subprocess.run(["jq", "-r", option("--jq")], input=text, text=True,
                              check=True, capture_output=True).stdout.rstrip("\n")
    print(text)

def change(event):
    state["pr"].update(state["after"].get(event, {}))
    (home / "state.json").write_text(json.dumps(state))

if args[0] == "pr" and (args[2] != "7" or option("--repo") != "Jertoc/photolab"):
    sys.exit("fake gh: wrong PR or repository")
if args[:2] == ["pr", "view"]:
    # As GitHub does, return only the fields that were asked for.
    reply({field: state["pr"][field] for field in option("--json").split(",")})
elif args[:2] == ["pr", "checks"]:
    change("checks")
elif args[:2] == ["pr", "ready"]:
    state["pr"]["isDraft"] = False
    change("ready")
elif args[:2] == ["pr", "merge"]:
    state["pr"].update(state="MERGED", mergeCommit={"oid": state["merge"]})
    change("merge")
elif args[0] == "api" and args[1].endswith("/git/ref/heads/main"):
    reply({"object": {"sha": state["main"]}})
elif args[0] == "api" and "/compare/" in args[1]:
    reply({"status": state["relation"]})
elif args[0] == "api" and args[1].endswith("/git/commits/" + state["merge"]):
    reply({"parents": [{"sha": state["main"]}]})
else:
    sys.exit("fake gh: unexpected call: " + " ".join(args))
'''


def review(verdict="Ready", head=HEAD, base=BASE, **author):
    return comment(f"## Fresh AI review — {verdict}\n\nHead `{head}`, base `{base}`.", **author)


def comment(body, association="OWNER", login="maintainer"):
    return {"author": {"login": login}, "authorAssociation": association, "body": body}


NO_REVIEW = "PR #7 has no review recorded."
NOT_READY = "PR #7 is not ready to merge. The verdict of its latest review is: "
CHANGES_REQUESTED = NOT_READY + "Changes requested."
OTHER_SHAS = "PR #7 has a Ready review of another head or base: "
NO_SHAS = "PR #7 has a Ready review that does not state both full SHAs directly below its heading"
OTHER_SHA = "PR #7 has a Ready review that names another full SHA, or its head and base the other way round."
TWO_VERDICTS = "PR #7 has a Ready review that also holds another verdict or review heading"
UNREADABLE = "PR #7 has a comment that looks like its latest review but is not in the form that counts for merging."
PAIR = f"Head `{HEAD}`, base `{BASE}`"
OLD_PAIR = f"Head `{OTHER}`, base `{BASE}`"
READY = "## Fresh AI review — Ready"
IGNORED = "Ignored a review of PR #7 by {}: no write access to the repository.\n"


class FinishPrTests(unittest.TestCase):
    def finish(self, comments, *args, after=None, head=HEAD, main=BASE, relation="ahead", script=ROOT / "bin/finish-pr",
               broken_jq=None, **fields):
        """Runs the script and returns its result, with the fake's calls as result.calls."""
        home = tempfile.TemporaryDirectory()
        self.addCleanup(home.cleanup)
        home = Path(home.name)
        pr = {
            "baseRefName": "main", "comments": comments, "headRefOid": head, "isCrossRepository": False,
            "isDraft": False, "mergeable": "MERGEABLE", "mergeCommit": None, "state": "OPEN",
            "statusCheckRollup": [{"name": "Build and test", "workflowName": "Test", "conclusion": "SUCCESS"}],
            **fields,
        }
        (home / "state.json").write_text(json.dumps(
            {"pr": pr, "after": after or {}, "main": main, "relation": relation, "merge": MERGE}))
        (home / "calls").touch()
        commands = home / "bin"
        commands.mkdir()
        fakes = {"gh": FAKE_GH, "sleep": "#!/bin/sh\n"}
        if broken_jq:
            # A jq that fails when it is asked for this field, and works otherwise.
            fakes["jq"] = f'#!/bin/sh\ncase "$*" in *{broken_jq}*) exit 5 ;; esac\nexec {shutil.which("jq")} "$@"\n'
        for name, text in fakes.items():
            (commands / name).write_text(text)
            (commands / name).chmod(0o755)
        result = subprocess.run(
            [str(script), "7", head, REAL_BASE if main == REAL_BASE else BASE, *args],
            cwd=home, timeout=60,
            env={**os.environ, "PATH": f"{commands}:{os.environ['PATH']}", "FAKE_GH": str(home)},
            capture_output=True, text=True)
        result.calls = (home / "calls").read_text().splitlines()
        self.assertNotIn("fake gh", result.stderr)
        return result

    def commands(self, result):
        """The `gh pr` calls that wait for CI or change the PR, in order."""
        return [call.split()[1] for call in result.calls if call.startswith("pr ") and not call.startswith("pr view ")]

    def assert_stops(self, result, message, commands=()):
        self.assertNotEqual(result.returncode, 0)
        self.assertEqual(result.stdout, "")
        self.assertIn(message, result.stderr)
        self.assertEqual(self.commands(result), list(commands))

    def assert_merges(self, result, commands=("checks", "merge"), head=HEAD, stderr=""):
        self.assertEqual((result.returncode, result.stderr), (0, stderr))
        self.assertIn(f"Merged PR #7 at {MERGE}.", result.stdout)
        self.assertEqual(self.commands(result), list(commands))
        self.assertIn(f"pr merge 7 --repo Jertoc/photolab --merge --match-head-commit {head}", result.calls)

    def problems(self, bodies):
        """Why the shared reader rejects each comment."""
        return ["".join(result.get("problem", "") for result in results) for results in self.read_reviews(bodies)]

    def read_reviews(self, bodies):
        """What the shared reader finds in each comment, for more cases than the script can run."""
        return json.loads(subprocess.run(
            ["jq", "-L", ROOT / "bin", 'include "pr-review"; [.[] | [merge_receipt]]'],
            input=json.dumps(bodies), check=True, capture_output=True, text=True).stdout)

    # Reviews that stop it at once, before the wait for CI, with and without --merge. The PR is a
    # draft, so a merge would also mark it ready.
    def assert_stops_early(self, comments, message):
        self.assert_each_stops_early([comments], message)

    def assert_each_stops_early(self, cases, message):
        runs = [(comments, args) for comments in cases for args in (["--merge"], [])]
        with ThreadPoolExecutor(4) as pool:
            results = pool.map(lambda run: self.finish(run[0], *run[1], isDraft=True), runs)
            for (comments, args), result in zip(runs, results, strict=True):
                with self.subTest(args=args, latest=comments[-1:]):
                    self.assert_stops(result, message)

    def test_no_review(self):
        self.assert_stops_early([], NO_REVIEW)
        self.assert_stops_early([comment("Looks fine to me."), comment("## QA: PASS")], NO_REVIEW)

    def test_changes_requested(self):
        self.assert_stops_early([review("Changes requested")], CHANGES_REQUESTED)

    def test_other_verdicts(self):
        for verdict in ["Not ready", "Ready?", "Pending"]:
            self.assert_stops_early([review(verdict)], NOT_READY + "Not Ready (unrecognized verdict).")

    def test_newer_review_that_is_not_ready(self):
        self.assert_stops_early([review(), review("Changes requested")], CHANGES_REQUESTED)
        self.assert_stops_early([review(), review("Not ready"), comment("Thanks.")], NOT_READY)

    def test_ready_review_of_another_head_or_base(self):
        self.assert_stops_early([review(head=OTHER)], f"{OTHER_SHAS}head {OTHER}, base {BASE}.")
        self.assert_stops_early([review(base=OTHER)], f"{OTHER_SHAS}head {HEAD}, base {OTHER}.")
        # The latest review decides, also when an older one matches.
        self.assert_stops_early([review(), review(head=OTHER)], OTHER_SHAS)

    def test_ready_review_without_both_full_shas(self):
        for shas in ["", f"Head `{HEAD}`.", f"Base `{BASE}`.", f"Head `{HEAD[:7]}`, base `{BASE[:7]}`.",
                     f"- Head: `{HEAD}`\n- Base: `{BASE[:7]}`"]:
            self.assert_stops_early([review(), comment(f"## Re-review — Ready\n\n{shas}")], NO_SHAS)

    def test_reviews_by_accounts_without_write_access_are_ignored(self):
        for association in ["CONTRIBUTOR", "NONE", None]:
            comments = [review(association=association, login="stranger")]
            self.assert_stops_early(comments, IGNORED.format("stranger") + NO_REVIEW)
        self.assert_stops_early([review(association="NONE", login="")], IGNORED.format("an unknown account"))
        # Nor can such an account hold up a merge. It is named once, however often the PR is checked.
        comments = [review(), review("Changes requested", association="NONE", login="stranger"), review(),
                    review("Changes requested", association="NONE", login="app")]
        self.assert_merges(self.finish(comments, "--merge", isDraft=True), ["checks", "ready", "merge"],
                           stderr=IGNORED.format("app, stranger"))

    def test_real_review_with_shas_on_separate_lines(self):
        comments = [comment(REAL_REVIEW), comment("## QA: PASS (T1 to T4)", "CONTRIBUTOR")]
        self.assert_merges(self.finish(comments, "--merge", head=REAL_HEAD, main=REAL_BASE), head=REAL_HEAD)
        # The same review doesn't cover another head.
        self.assert_stops_early(comments, OTHER_SHAS)

    # Text that isn't the latest review's own verdict or SHAs. An older review decides nothing here.
    def test_older_form_does_not_count(self):
        approved = f"Fresh review approved head `{HEAD}` against live base `{BASE}`."
        for body in [f"> {approved}\n\nThis was withdrawn.", approved]:
            for before in [[review("Changes requested")], []]:
                self.assert_stops_early([*before, comment(body)], UNREADABLE)

    def test_shas_that_are_not_stated_directly_below_the_heading(self):
        texts = [f"> {PAIR}.", f"> - Head: `{HEAD}`\n> - Base: `{BASE}`", f"- > {PAIR}",
                 f"> The author wrote:\n{PAIR}.", f"~~~\n{PAIR}\n~~~", f"```\n{PAIR}\n```", f"```\n{PAIR}",
                 f"- ```\n  x\n  ```\n\n```\n{PAIR}\n```", f"<!--\n\n{PAIR}\n-->", f"    {PAIR}",
                 f"Reviewed commits:\n{PAIR}", f"Reviewed commits:\n\n{PAIR}",
                 # Nor in a sentence, or with something else between them.
                 f"Head `{HEAD}` not reviewed. Previous base `{BASE}`.", f"Not reviewed: head `{HEAD}`, base `{BASE}`.",
                 f"{PAIR} not reviewed.", f"Head `{HEAD}` and base `{BASE}`.",
                 f"- Head: `{HEAD}` not reviewed\n- Base: `{BASE}`",
                 f"- Head: `{HEAD}`\n- Checked: the diff\n- Base: `{BASE}`", f"- Head: `{HEAD}`\n\n- Base: `{BASE}`",
                 f"- Previous review:\n  - Head: `{HEAD}`\n  - Base: `{BASE}`"]
        self.assert_each_stops_early([[comment(f"{READY}\n\n{text}")] for text in texts], NO_SHAS)

    def test_one_review_gives_one_head_and_base(self):
        forms = ["Head `{}`, base `{}`.", "- Head `{}`, base `{}`", "- Head: `{}`\n- Base: `{}`", "Head: `{}`\nBase: `{}`"]
        bodies = [f"{READY}\n\n{first.format(*pairs[0])}{between}{second.format(*pairs[1])}"
                  for first, second in itertools.product(forms, forms) for between in ["\n", "\n\n", "\n\nAfter the fix:\n"]
                  for other in [(OTHER, BASE), (HEAD, OTHER)] for pairs in [((HEAD, BASE), other), (other, (HEAD, BASE))]]
        # Whatever is around the other SHA, and whichever letters it has.
        others = [f"Head  `{OTHER}`, base `{BASE}`.", f"Head\t`{OTHER}`,\tbase\t`{BASE}`", f"Head {OTHER}, base {BASE}",
                  f"Head=`{OTHER}`", f"`{OTHER}` is the head.", f"| {OTHER} |", f"Head _{OTHER}_", f"head{OTHER}x",
                  f"https://github.com/Jertoc/photolab/commit/{OTHER}", f"[{OTHER[:7]}](../commit/{OTHER})", OTHER, "5" * 64,
                  f"<!-- {OTHER} -->", f"> {OLD_PAIR}", f"```\n{OLD_PAIR}\n```", f"  - Base: `{OTHER}`", f"`{'aB' * 20}`",
                  f"The previous head was `{OTHER}`.",
                  # The stated ones the other way round.
                  f"Head `{BASE}`, base `{HEAD}`.", f"- Head: `{BASE}`", f"**Base**  {HEAD}"]
        bodies += [f"{READY}\n\n{PAIR}.{between}{other}" for between in [" ", "\n", "\n\n"] for other in others]
        bodies += [f"## Re-review of {OTHER} — Ready\n\n{PAIR}."]
        for body, problem in zip(bodies, self.problems(bodies), strict=True):
            with self.subTest(body=body):
                self.assertIn("names another full SHA", problem)
        for pairs in [f"{PAIR}.\nHead  `{OTHER}`, base `{BASE}`.", f"{OLD_PAIR}.\n{PAIR}.", f"{PAIR}.\nHead `{BASE}`, base `{HEAD}`."]:
            self.assert_stops_early([review("Changes requested"), comment(f"{READY}\n\n{pairs}")], OTHER_SHA)

    def other_verdicts(self):
        """Text that gives a verdict or starts a review, in every markup, but not as a review in the documented form."""
        others = ["## Changes requested", "**Verdict: Changes requested**", "Changes requested.", "changes\nrequested",
                  "**Changes** requested", "## Re-review — Changes requested", "Changes requested\n---", "> Changes requested",
                  "```\nChanges requested\n```", "I am requesting changes.", "## Not ready", "This is **not** ready.",
                  "Not-ready", "**Verdict: blocked**", "## Re-review — Blocked", "This review was withdrawn.",
                  'It replaces the earlier "Changes requested".', "My verdict is no.",
                  "**Fresh review: blocked.** The export fails, and more.", "Review of `1111111`: approved, with a long remark after it."]
        # Another review heading or verdict, whatever it says and however it is written.
        headings = ["Re-review after the CI failure — Blocked", "Re-review after the CI failure: pending", "Second review — Ready",
                    "Verdict", "Blocked", "Rejected", "Withdrawn", "Approved", "Ready", "Review notes"]
        for heading in headings:
            others += [f"## {heading}", f"  ###### {heading}", f"> # {heading}", f"- ## {heading}", f"```\n## {heading}\n```",
                       f"{heading}\n---", f"{heading}\n===", f"<h2>{heading}</h2>"]
        for heading in headings[:-2]:
            others += [f"**{heading}**", heading, f"> _{heading}_"]
        return others

    def test_one_review_gives_one_verdict(self):
        others = self.other_verdicts()
        bodies = [f"{READY}\n\n{PAIR}.\n\n{other}\n\nMore text." for other in others]
        bodies += [f"{READY}\n\n{PAIR}.\n{other}" for other in others]
        bodies += [f"{READY}\n\n{other}\n\n{PAIR}." for other in others]
        bodies += ["## Re-review after changes requested — Ready\n\n" + PAIR, "## Fresh AI review, blocked — Ready\n\n" + PAIR]
        for body, problem in zip(bodies, self.problems(bodies), strict=True):
            with self.subTest(body=body):
                self.assertIn("also holds another verdict or review heading", problem)
        for other in ["Changes requested.", "## Re-review after the CI failure — Blocked", "**Second review: pending**"]:
            for text in [f"{other}\n\n{PAIR}.", f"{PAIR}.\n\n{other}"]:
                self.assert_stops_early([comment(f"{READY}\n\n{text}")], TWO_VERDICTS)

    def test_heading_gives_one_verdict(self):
        for verdicts in ["— Changes requested — Ready", "— Blocked — Ready", "– Blocked – Ready", "- Blocked - Ready",
                         ": Blocked: Ready", "— Blocked: Ready", ": Blocked — Ready", "— Ready — Ready", "(blocked?) — Ready",
                         "| Blocked — Ready", "→ Blocked — Ready", "— — Ready", "—Blocked — Ready", "— ~~Ready~~ Ready"]:
            with self.subTest(verdicts=verdicts):
                result = self.finish([review(), comment(f"## Fresh AI review {verdicts}\n\n{PAIR}.")], "--merge", isDraft=True)
                self.assertNotEqual(result.returncode, 0)
                self.assertEqual(self.commands(result), [])
        for verdicts in ["— Ready — Changes requested", "— Ready — Blocked", ": Ready: not ready"]:
            self.assert_stops_early([review(), comment(f"## Fresh AI review {verdicts}\n\n{PAIR}.")], NOT_READY)
        for heading in ["Fresh AI review — Ready", "Re-review after the CI failure — Ready", "Re-review: **Ready**",
                        "Third review - ready", "Re-review of #303, head `1111111` – Ready", "Review of the CI/CD fix — Ready"]:
            with self.subTest(heading=heading):
                self.assert_merges(self.finish([comment(f"## {heading}\n\n{PAIR}.")], "--merge"))

    # The same text in a newer comment of its own stops the merge too, so an older Ready doesn't decide.
    def test_newer_verdict_in_any_form(self):
        others = [f"{other}{shas}" for other in self.other_verdicts() for shas in ["", f"\n\n{PAIR}."]]
        for other, result in zip(others, self.read_reviews(others), strict=True):
            with self.subTest(body=other):
                self.assertEqual(len(result), 1)
                # A Ready review in the documented form is the one that may merge.
                documented = other in [f"{marks} Second review — Ready\n\n{PAIR}." for marks in ["##", "  ######"]]
                self.assertEqual(result[0].get("verdict") == "Ready", documented)
        newer = [comment(f"{other}\n\n{PAIR}.") for other in [
            "## Blocked", "## Rejected", "## Withdrawn", "**Blocked**", "Rejected\n---", "<h2>Withdrawn</h2>", "Blocked"]]
        self.assert_each_stops_early([[review(), body] for body in newer], UNREADABLE)
        for body in newer:
            for event, commands in [("checks", ["checks"]), ("ready", ["checks", "ready"])]:
                with self.subTest(body=body, event=event):
                    result = self.finish([review()], "--merge", isDraft=True, after={event: {"comments": [review(), body]}})
                    self.assert_stops(result, UNREADABLE, commands)

    def test_other_comments_do_not_matter(self):
        # The first ones are how CI, QA and screenshot comments on real PRs start.
        for text in [f"**CI on `{OTHER}` failed, so K15 is not met yet.** One test failed.", "## Preview\n\nSee above.",
                     f"**K14: QA's screenshot from the running app**, on head `{OTHER}`, base `{BASE}`.",
                     f"## QA, interim: a double-click can stack photos\n\n- Head: `{OTHER}`\n- Base: `{BASE}`",
                     "Screenshot for R8, taken by the QA agent.", "Preview: see below", "Previews\n---", "I already rebased this."]:
            with self.subTest(text=text):
                self.assert_merges(self.finish([review(), comment(text)], "--merge"))
        self.assert_merges(self.finish([comment(f"{READY}\n\n{PAIR}.\n\n## Preview\n\nNot run again for this verdict.")], "--merge"))

    def test_fenced_or_quoted_ready_review_does_not_count(self):
        ready = f"{READY}\n\n{PAIR}."
        bodies = [f"~~~markdown\n{ready}\n~~~", f"```\n{ready}\n```", f"Example:\n\n~~~\n{ready}\n~~~",
                  "\n".join("> " + line for line in ready.split("\n")), f"    {ready}", f"My view:\n\n{ready}"]
        self.assert_each_stops_early(
            [[*before, comment(body)] for body in bodies for before in ([review("Changes requested")], [])], UNREADABLE)

    def test_newer_changes_requested_is_never_skipped(self):
        for indent in ["", " ", "  ", "   "]:
            self.assert_stops_early([review(), comment(f"{indent}## Fresh AI review — Changes requested")], CHANGES_REQUESTED)
        bodies = ["    ## Fresh AI review — Changes requested", "Fresh AI review — Changes requested\n---",
                  "**Fresh review: not ready.**", "**Fresh AI review — Changes** requested", "Changes requested: see below.",
                  "> ## Fresh AI review — Ready\n\nThis was withdrawn.", "<h2>Fresh AI review — blocked</h2>",
                  "- ```\n  x\n  ```\n## Fresh AI review — Changes requested\n```\n```", "Verdict: no."]
        self.assert_each_stops_early([[review(), comment(body)] for body in bodies], UNREADABLE)
        # A newer review in the right form decides again, and other comments don't matter.
        self.assert_merges(self.finish(
            [comment("**Fresh review: not ready.**"), review(), comment("## QA: PASS\n\nThe review was read.")], "--merge"))

    def test_documented_forms_merge(self):
        for shas in [f"{PAIR}. CI passes.", f"- {PAIR}", f"**Head** `{HEAD}`, **base** `{BASE}` (live `main`).",
                     f"- Head: `{HEAD}`\n- Base: `{BASE}`", f"**Head:** `{HEAD}`\n**Base:** `{BASE}`",
                     # The same pair again, a short SHA, and words that don't give another verdict.
                     f"{PAIR}.\n\n- Head: `{HEAD}`\n- Base: `{BASE}`\n\nThe previous head was `{OTHER[:12]}`.",
                     f"{PAIR}.\n\n```\nx\n```\n\n> y\n\nThe [earlier review](https://example.com/a/b/c/d) is answered.\n\n"
                     "### Findings\n\nNo blocking findings. The changes are fine.\n\n---\n\n## Checked\n\nx\n\n## Not checked"]:
            for body in [f"{READY}\n\n{shas}", f"  {READY}\r\n\r\n{shas}\r\n"]:
                with self.subTest(body=body):
                    self.assert_merges(self.finish([comment(body)], "--merge"))

    def test_failed_reads_stop_it(self):
        self.assert_stops(self.finish([review()], "--merge", isDraft=True, broken_jq="isDraft"), "", ["checks"])
        self.assert_stops(self.finish([review()], "--merge", isDraft=None), "isDraft is missing", ["checks"])
        for field in ["headRefOid", "ignored_reviewers", "merge_reviews", "statusCheckRollup"]:
            self.assert_stops(self.finish([review()], "--merge", broken_jq=field), "")
        self.assert_stops(self.finish([review()], "--merge", broken_jq="mergeable"), "needs a clean merge", ["checks"])

    def test_runs_through_a_symlink(self):
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder) / "first").symlink_to(ROOT / "bin/finish-pr")
            (Path(folder) / "second").symlink_to("first")
            self.assert_merges(self.finish([review()], "--merge", script=Path(folder) / "second"))

    def test_ready_review_merges(self):
        for association in ["OWNER", "MEMBER", "COLLABORATOR"]:
            with self.subTest(association=association):
                self.assert_merges(self.finish([review(association=association)], "--merge"))

    def test_ready_review_after_changes_requested_merges(self):
        self.assert_merges(self.finish(
            [review("Changes requested", head=OTHER), review(), comment("## QA: PASS", "CONTRIBUTOR")], "--merge"))

    def test_draft_is_marked_ready_then_merged(self):
        self.assert_merges(self.finish([review()], "--merge", isDraft=True), ["checks", "ready", "merge"])

    def test_without_merge_changes_nothing(self):
        result = self.finish([review()], isDraft=True)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stdout, f"PR #7 passed the delivery checks at {HEAD}.\n")
        self.assertEqual(self.commands(result), ["checks"])

    def test_review_that_arrives_during_ci(self):
        for args in [["--merge"], []]:
            for newer, message in [(review("Changes requested"), CHANGES_REQUESTED), (review(head=OTHER), OTHER_SHAS)]:
                with self.subTest(args=args, message=message):
                    self.assert_stops(
                        self.finish([review()], *args, isDraft=True, after={"checks": {"comments": [review(), newer]}}),
                        message, ["checks"])

    def test_review_deleted_during_ci(self):
        self.assert_stops(self.finish([review()], "--merge", after={"checks": {"comments": []}}), NO_REVIEW, ["checks"])

    def test_review_that_arrives_while_marking_ready(self):
        self.assert_stops(
            self.finish([review()], "--merge", isDraft=True,
                        after={"ready": {"comments": [review(), review("Changes requested")]}}),
            CHANGES_REQUESTED, ["checks", "ready"])

    # The checks from before issue #303 still hold with a Ready review.
    def test_other_checks_still_stop_it(self):
        failed = [{"name": "Build and test", "workflowName": "Test", "conclusion": "FAILURE"}]
        for message, commands, options in [
                ("outside the reviewed repository or head", [], {"headRefOid": OTHER}),
                ("outside the reviewed repository or head", [], {"state": "CLOSED"}),
                (f"Main is at {OTHER}", [], {"main": OTHER}),
                ("does not contain main", [], {"relation": "diverged"}),
                ("did not register", [], {"statusCheckRollup": []}),
                ("needs a clean merge", ["checks"], {"statusCheckRollup": failed}),
                ("needs a clean merge", ["checks"], {"mergeable": "CONFLICTING"}),
                ("outside the reviewed repository or head", ["checks"], {"after": {"checks": {"headRefOid": OTHER}}})]:
            with self.subTest(message=message, options=options):
                self.assert_stops(self.finish([review()], "--merge", isDraft=True, **options), message, commands)


if __name__ == "__main__":
    unittest.main()
