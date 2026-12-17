"""bin/deploy-local's guard against installing an older or diverged build, and its
snapshot of an older catalog before an upgrade.

The guard cases build a small throwaway git history and a fake installed executable
that answers `--version --json` the way Photo Lab does.
"""
from contextlib import closing
import importlib.machinery
import importlib.util
import os
from pathlib import Path
import sqlite3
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


def make_catalog(path, version):
    """Write a small Photo Lab catalog that reports the given schema version."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with closing(sqlite3.connect(path)) as database:
        database.executescript(f"""
            PRAGMA application_id = 1346915394;
            PRAGMA user_version = {version};
            CREATE TABLE photos (id TEXT NOT NULL PRIMARY KEY, path TEXT NOT NULL UNIQUE,
                width INTEGER NOT NULL, height INTEGER NOT NULL, recipe TEXT NOT NULL);
            INSERT INTO photos VALUES ('id', '/photos/one.png', 32, 20, '{{"exposure":120}}');
        """)
        database.commit()


def catalog_rows(path):
    with closing(sqlite3.connect(path.as_uri() + "?mode=ro", uri=True)) as database:
        version = database.execute("PRAGMA user_version").fetchone()[0]
        return version, database.execute("SELECT * FROM photos").fetchall()


class PreUpgradeSnapshotTests(unittest.TestCase):
    """bin/deploy-local snapshots an older catalog before installing a build that migrates it.

    Fake executables stand in for the build; no live catalog or installation is touched.
    """

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="photolab-deploy-test-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.catalog = self.root / "share/photolab/catalog.sqlite3"

    def fake_build(self, schema):
        executable = self.root / f"build-v{schema}/bin/photolab"
        executable.parent.mkdir(parents=True, exist_ok=True)
        executable.write_text(f'#!/bin/sh\n[ "$1" = catalog-version ] && echo {schema} && exit 0\nexit 1\n')
        executable.chmod(0o755)
        return executable

    def snapshots(self):
        return sorted(self.catalog.parent.glob("pre-v*.sqlite3"))

    def test_snapshots_a_v6_catalog_before_a_v7_build(self):
        make_catalog(self.catalog, 6)
        before = self.catalog.read_bytes()
        version = deploy.catalog_version(self.fake_build(7))
        self.assertEqual(version, 7)
        snapshot = deploy.backup_catalog(self.catalog, version)
        self.assertIsNotNone(snapshot)
        self.assertEqual(self.snapshots(), [snapshot])
        self.assertTrue(snapshot.name.startswith("pre-v7-"))
        self.assertEqual(catalog_rows(snapshot), catalog_rows(self.catalog))
        self.assertEqual(catalog_rows(snapshot)[0], 6)
        # The live catalog is read, never written.
        self.assertEqual(self.catalog.read_bytes(), before)

    def test_snapshots_every_older_catalog(self):
        for version in range(1, 7):
            with self.subTest(version=version):
                self.catalog.parent.mkdir(parents=True, exist_ok=True)
                for path in self.catalog.parent.iterdir():
                    path.unlink()
                make_catalog(self.catalog, version)
                snapshot = deploy.backup_catalog(self.catalog, 7)
                self.assertIsNotNone(snapshot)
                self.assertEqual(catalog_rows(snapshot)[0], version)

    def test_skips_a_catalog_already_at_the_build_version(self):
        make_catalog(self.catalog, 7)
        self.assertIsNone(deploy.backup_catalog(self.catalog, deploy.catalog_version(self.fake_build(7))))
        self.assertEqual(self.snapshots(), [])

    def test_refuses_a_catalog_newer_than_the_build(self):
        make_catalog(self.catalog, 7)
        with self.assertRaisesRegex(RuntimeError, "newer than this build"):
            deploy.backup_catalog(self.catalog, deploy.catalog_version(self.fake_build(6)))
        self.assertEqual(self.snapshots(), [])

    def test_does_nothing_without_a_catalog(self):
        self.assertIsNone(deploy.backup_catalog(self.catalog, 7))

    def test_the_built_photolab_reports_the_current_schema_and_gets_a_snapshot(self):
        # CTest passes the real executable; run directly, only the fakes above are used.
        executable = os.environ.get("PHOTOLAB_EXECUTABLE")
        if not executable:
            self.skipTest("PHOTOLAB_EXECUTABLE is not set")
        self.assertEqual(deploy.catalog_version(executable), 14)
        make_catalog(self.catalog, 13)
        snapshot = deploy.backup_catalog(self.catalog, deploy.catalog_version(executable))
        self.assertTrue(snapshot.name.startswith("pre-v14-"))


if __name__ == "__main__":
    unittest.main()
