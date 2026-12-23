"""When bin/finish-pr merges a PR, and when it stops.

Each case runs the real script with a fake `gh` first on PATH. The fake answers
from a JSON file, records every call, and can change the PR when CI finishes or
the PR is marked ready, so no network or GitHub login is needed.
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
OTHER = "3" * 40
MERGE = "4" * 40

FAKE_GH = r'''#!/usr/bin/env python3
import json, os, subprocess, sys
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


def review(verdict="Ready", head=HEAD, base=BASE, association="OWNER"):
    return comment(f"## Fresh AI review — {verdict}\n\nHead `{head}`, base `{base}`.", association)


def comment(body, association="OWNER"):
    return {"authorAssociation": association, "body": body}


NO_REVIEW = "PR #7 has no review recorded."
NOT_READY = "PR #7 is not ready to merge. The verdict of its latest review is: "
CHANGES_REQUESTED = NOT_READY + "Changes requested."
OTHER_SHAS = "PR #7 has a Ready review of another head or base: "
NO_SHAS = "PR #7 has a Ready review that does not state both full SHAs"


class FinishPrTests(unittest.TestCase):
    def finish(self, comments, *args, after=None, main=BASE, relation="ahead", **fields):
        """Runs the script and returns its result, with the fake's calls as result.calls."""
        home = tempfile.TemporaryDirectory()
        self.addCleanup(home.cleanup)
        home = Path(home.name)
        pr = {
            "baseRefName": "main", "comments": comments, "headRefOid": HEAD, "isCrossRepository": False,
            "isDraft": False, "mergeable": "MERGEABLE", "mergeCommit": None, "state": "OPEN",
            "statusCheckRollup": [{"name": "Build and test", "workflowName": "Test", "conclusion": "SUCCESS"}],
            **fields,
        }
        (home / "state.json").write_text(json.dumps(
            {"pr": pr, "after": after or {}, "main": main, "relation": relation, "merge": MERGE}))
        (home / "calls").touch()
        commands = home / "bin"
        commands.mkdir()
        for name, text in {"gh": FAKE_GH, "sleep": "#!/bin/sh\n"}.items():
            (commands / name).write_text(text)
            (commands / name).chmod(0o755)
        result = subprocess.run(
            [str(ROOT / "bin/finish-pr"), "7", HEAD, BASE, *args], cwd=home, timeout=60,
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

    def assert_merges(self, result, commands=("checks", "merge")):
        self.assertEqual((result.returncode, result.stderr), (0, ""))
        self.assertIn(f"Merged PR #7 at {MERGE}.", result.stdout)
        self.assertEqual(self.commands(result), list(commands))
        self.assertIn(f"pr merge 7 --repo Jertoc/photolab --merge --match-head-commit {HEAD}", result.calls)

    # Reviews that stop it at once, before the wait for CI, with and without --merge. The PR is a
    # draft, so a merge would also mark it ready.
    def assert_stops_early(self, comments, message):
        for args in [["--merge"], []]:
            with self.subTest(args=args):
                self.assert_stops(self.finish(comments, *args, isDraft=True), message)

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
                     f"- Head: `{HEAD}`\n- Base: `{BASE}`"]:
            self.assert_stops_early([review(), comment(f"## Re-review — Ready\n\n{shas}")], NO_SHAS)

    def test_reviews_by_accounts_without_write_access_do_not_count(self):
        for association in ["CONTRIBUTOR", "NONE", None]:
            self.assert_stops_early([review(association=association)], NO_REVIEW)
        # Nor can such an account hold up a merge.
        self.assert_merges(self.finish([review(), review("Changes requested", association="NONE")], "--merge"))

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
