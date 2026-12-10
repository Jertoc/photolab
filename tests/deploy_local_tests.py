"""The guard in bin/deploy-local that refuses to install an older or diverged build.

Each case builds a small throwaway git history and a fake installed executable
that answers `--version --json` the way Photo Lab does.
"""
import importlib.machinery
import importlib.util
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent


def load_deploy_local():
    loader = importlib.machinery.SourceFileLoader("deploy_local", str(ROOT / "bin/deploy-local"))
    spec = importlib.util.spec_from_loader("deploy_local", loader)
    module = importlib.util.module_from_spec(spec)
    loader.exec_module(module)
    return module


deploy = load_deploy_local()


class OlderBuildGuardTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="photolab-deploy-test-")
        self.addCleanup(self.temp.cleanup)
        self.repo = Path(self.temp.name) / "repo"
        self.git("init", "--quiet", "--initial-branch=main", str(self.repo), at=None)
        # main: A - B; feature: A - C (diverged from main)
        self.a = self.commit("A")
        self.b = self.commit("B")
        self.git("switch", "--quiet", "-c", "feature", self.a)
        self.c = self.commit("C")
        self.git("update-ref", "refs/remotes/origin/main", self.b)
        self.installed = Path(self.temp.name) / "bin/photolab"

    def git(self, *args, at=True):
        command = ["git", "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                   "-c", "commit.gpgsign=false"]
        if at:
            command += ["-C", str(self.repo)]
        return subprocess.check_output(command + list(args), text=True).strip()

    def commit(self, message):
        self.git("commit", "--quiet", "--allow-empty", "-m", message)
        return self.git("rev-parse", "HEAD")

    def install(self, script):
        self.installed.parent.mkdir(parents=True, exist_ok=True)
        self.installed.write_text("#!/bin/sh\n" + script + "\n")
        self.installed.chmod(0o755)

    def install_commit(self, commit):
        self.install(f"echo '{{\"version\":\"0.1.0\",\"commit\":\"{commit}\",\"catalogVersion\":6}}'")

    def reason(self, deploying, main=True):
        return deploy.older_build_reason(self.repo, self.installed, deploying, self.b if main else None)

    def test_allows_a_first_install(self):
        self.assertIsNone(self.reason(self.b))

    def test_treats_a_build_without_a_commit_as_older(self):
        self.install("echo 0.1.0")
        self.assertIsNone(self.reason(self.a))
        self.install("exit 1")
        self.assertIsNone(self.reason(self.a))
        self.install_commit("unknown")
        self.assertIsNone(self.reason(self.a))

    def test_allows_the_same_or_a_newer_build(self):
        self.install_commit(self.a[:12])
        self.assertIsNone(self.reason(self.b))
        self.install_commit(self.b[:12] + "-dirty")
        self.assertIsNone(self.reason(self.b))

    def test_refuses_an_older_build(self):
        self.install_commit(self.b[:12])
        self.assertIn("older or diverged", self.reason(self.a))

    def test_refuses_a_diverged_build(self):
        self.install_commit(self.b[:12])
        self.assertIn("older or diverged", self.reason(self.c, main=False))

    def test_refuses_a_commit_the_repository_lacks(self):
        self.install_commit("0123456789ab")
        self.assertIn("does not have", self.reason(self.b))

    def test_refuses_replacing_a_main_build_with_one_off_main(self):
        self.install_commit(self.a[:12])
        self.assertIn("is on origin/main", self.reason(self.c))
        # Without a known origin/main, only ancestry decides.
        self.assertIsNone(self.reason(self.c, main=False))

    def test_allows_updating_a_build_that_is_off_main(self):
        self.install_commit(self.c[:12])
        self.git("switch", "--quiet", "feature")
        newer = self.commit("D")
        self.assertIsNone(self.reason(newer))

    def test_reads_the_identity_of_a_fake_build(self):
        self.install_commit(self.a[:12])
        self.assertEqual(deploy.build_identity(self.installed)["commit"], self.a[:12])
        self.assertIsNone(deploy.build_identity(Path(self.temp.name) / "missing"))


if __name__ == "__main__":
    unittest.main()
