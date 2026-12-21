"""bin/deploy-local's guard against installing an older or diverged build, and its
snapshot of every older catalog (current, recent, and default; issue #243) before an upgrade,
and how it closes and reopens Photo Lab on any desktop (issue #253).

The guard cases build a small throwaway git history and a fake installed executable
that answers `--version --json` the way Photo Lab does.
"""
import contextlib
from contextlib import closing
import importlib.machinery
import importlib.util
import io
import json
import os
from pathlib import Path
import sqlite3
import subprocess
import tempfile
import unittest
from unittest import mock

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


class CatalogSettingsSnapshotTests(unittest.TestCase):
    """bin/deploy-local finds every catalog to snapshot through the per-user settings file under
    $XDG_CONFIG_HOME/photolab (issue #243): the current and recent catalogs and the default one, each once,
    skipping those that are gone.
    """

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="photolab-deploy-test-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.config = self.root / "config"
        self.default = self.root / "share/photolab/catalog.sqlite3"
        self.settings = self.config / "photolab/catalogs.json"

    def write_settings(self, current=None, recent=()):
        self.settings.parent.mkdir(parents=True, exist_ok=True)
        settings = {"version": 1, "recentCatalogs": [str(path) for path in recent]}
        if current:
            settings["currentCatalog"] = str(current)
        self.settings.write_text(json.dumps(settings))

    def test_reads_the_settings_file_under_xdg_config_home(self):
        previous = os.environ.get("XDG_CONFIG_HOME")
        self.addCleanup(lambda: os.environ.__setitem__("XDG_CONFIG_HOME", previous) if previous is not None
                        else os.environ.pop("XDG_CONFIG_HOME", None))
        os.environ["XDG_CONFIG_HOME"] = str(self.config)
        self.assertEqual(deploy.catalog_settings_path(), self.settings)
        # A relative value is ignored, as the XDG specification asks.
        os.environ["XDG_CONFIG_HOME"] = "relative"
        self.assertEqual(deploy.catalog_settings_path(), Path.home() / ".config/photolab/catalogs.json")
        os.environ.pop("XDG_CONFIG_HOME")
        self.assertEqual(deploy.catalog_settings_path(), Path.home() / ".config/photolab/catalogs.json")

    def test_snapshots_the_current_recent_and_default_catalogs_once_each(self):
        client = self.root / "clients/acme.sqlite3"
        family = self.root / "family/catalog.sqlite3"
        # Another catalog in the same folder as acme, so their snapshots share a folder.
        beside = self.root / "clients/other.sqlite3"
        missing = self.root / "gone/missing.sqlite3"
        for path in (client, family, beside, self.default):
            make_catalog(path, 13)
        link = self.root / "link-to-acme.sqlite3"
        link.symlink_to(client)
        self.write_settings(current=client, recent=[client, link, family, missing, beside, "relative.sqlite3",
                                                    self.default])
        catalogs = deploy.known_catalogs(self.settings, self.default)
        self.assertEqual(catalogs, [client.resolve(), family.resolve(), beside.resolve(), self.default.resolve()])

        before = {path: path.read_bytes() for path in catalogs}
        snapshots = deploy.backup_catalogs(catalogs, 14)
        self.assertEqual(len(snapshots), 4)
        self.assertEqual(len(set(snapshots)), 4)
        for catalog in catalogs:
            beside_it = [snapshot for snapshot in snapshots if snapshot.parent == catalog.parent
                         and snapshot.name.startswith(f"pre-v14-{catalog.stem}-")]
            self.assertEqual(len(beside_it), 1, catalog)
            self.assertEqual(catalog_rows(beside_it[0]), catalog_rows(catalog))
            self.assertEqual(catalog.read_bytes(), before[catalog])
        self.assertFalse(missing.exists())
        self.assertFalse(missing.parent.exists())

        # A second deploy writes new snapshots rather than over the first ones.
        again = deploy.backup_catalogs(catalogs, 14)
        self.assertEqual(len(again), 4)
        self.assertFalse(set(again) & set(snapshots))
        for snapshot in snapshots:
            self.assertTrue(snapshot.exists())

    def test_snapshots_the_default_catalog_without_a_settings_file(self):
        make_catalog(self.default, 13)
        self.assertEqual(deploy.known_catalogs(self.settings, self.default), [self.default.resolve()])
        self.assertEqual(deploy.known_catalogs(self.settings, self.root / "none.sqlite3"), [])

    def test_skips_missing_catalogs_without_failing(self):
        self.write_settings(current=self.root / "gone.sqlite3", recent=[self.root / "gone.sqlite3",
                                                                        self.root / "also-gone.sqlite3"])
        self.assertEqual(deploy.known_catalogs(self.settings, self.default), [])
        self.assertEqual(deploy.backup_catalogs([], 14), [])
        make_catalog(self.default, 14)
        self.assertEqual(deploy.known_catalogs(self.settings, self.default), [self.default.resolve()])
        # Already current: nothing to snapshot.
        self.assertEqual(deploy.backup_catalogs([self.default.resolve()], 14), [])

    def test_an_unreadable_settings_file_still_snapshots_the_default_catalog(self):
        make_catalog(self.default, 13)
        self.settings.parent.mkdir(parents=True)
        for text in ("{not json", "[]", '{"currentCatalog": 3, "recentCatalogs": "x"}'):
            with self.subTest(text=text):
                self.settings.write_text(text)
                self.assertEqual(deploy.known_catalogs(self.settings, self.default), [self.default.resolve()])

    def test_a_catalog_that_cant_be_snapshotted_stops_the_deployment_naming_it(self):
        good, broken = self.root / "good.sqlite3", self.root / "broken.sqlite3"
        make_catalog(good, 13)
        broken.write_bytes(b"not a database, but long enough to be read as one" * 4)
        with self.assertRaisesRegex(RuntimeError, f"Could not snapshot the catalog {broken}"):
            deploy.backup_catalogs([good, broken], 14)
        # The snapshot already written stays, and the broken file is left as it was.
        self.assertEqual(len(list(self.root.glob("pre-v14-good-*.sqlite3"))), 1)
        self.assertEqual(broken.read_bytes(), b"not a database, but long enough to be read as one" * 4)
        newer = self.root / "newer.sqlite3"
        make_catalog(newer, 15)
        with self.assertRaisesRegex(RuntimeError, f"{newer}.*newer than this build"):
            deploy.backup_catalogs([newer], 14)

    def test_reads_the_file_the_app_writes(self):
        # The keys Photo Lab writes (src/editor/catalogsettings.cpp), with its backup schedule beside them.
        client = self.root / "client.sqlite3"
        make_catalog(client, 13)
        self.settings.parent.mkdir(parents=True)
        self.settings.write_text(json.dumps({
            "version": 1, "currentCatalog": str(client), "recentCatalogs": [str(client), str(self.default)],
            "backupSchedule": {"interval": "weekly", "folder": str(self.root), "keep": 0}, "lastBackups": {}}))
        self.assertEqual(deploy.known_catalogs(self.settings, self.default), [client.resolve()])


class CloseAndReopenTests(unittest.TestCase):
    """Closing and reopening Photo Lab on Hyprland and on any other desktop (issue #253). The processes,
    commands, and clock are stand-ins: nothing on this machine is asked, closed, or started.
    """

    def setUp(self):
        self.executable = Path("/opt/photolab-test/bin/photolab")
        self.commands = []
        self.now = 0
        self.environment({})
        self.patch(deploy, "run", lambda *command: self.commands.append(command))
        self.patch(deploy.time, "monotonic", lambda: self.now)
        self.patch(deploy.time, "sleep", self.sleep)
        self.printed = io.StringIO()
        redirected = contextlib.redirect_stdout(self.printed)
        redirected.__enter__()
        self.addCleanup(redirected.__exit__, None, None, None)

    def patch(self, target, name, value):
        patcher = mock.patch.object(target, name, value)
        patcher.start()
        self.addCleanup(patcher.stop)

    def environment(self, values):
        patcher = mock.patch.dict(os.environ, values, clear=True)
        patcher.start()
        self.addCleanup(patcher.stop)

    def sleep(self, seconds):
        self.now += seconds

    def tools(self, *present):
        self.patch(deploy.shutil, "which", lambda name: f"/usr/bin/{name}" if name in present else None)

    def running_until(self, closed_at):
        self.patch(deploy, "app_processes",
                   lambda: {42: self.executable} if self.now < closed_at else {})

    def no_hyprctl(self):
        def refuse(*command):
            raise AssertionError(f"ran {command}")
        self.patch(deploy, "output", refuse)

    def hyprland(self, windows):
        self.environment({"HYPRLAND_INSTANCE_SIGNATURE": "test"})
        self.tools("hyprctl", "systemd-run")
        self.patch(deploy, "output", lambda *command: json.dumps(windows))

    def test_does_nothing_when_photo_lab_is_not_running(self):
        self.tools()
        self.no_hyprctl()
        self.running_until(0)
        deploy.close_windows()
        self.assertEqual((self.commands, self.printed.getvalue()), ([], ""))

    def test_asks_for_the_window_to_be_closed_without_hyprland(self):
        for signature, tools in (({}, ("hyprctl",)), ({"HYPRLAND_INSTANCE_SIGNATURE": "test"}, ())):
            with self.subTest(signature=signature, tools=tools):
                self.now = 0
                self.environment(signature)
                self.tools(*tools)
                self.no_hyprctl()
                self.running_until(100)
                deploy.close_windows()
                self.assertGreaterEqual(self.now, 100)
                self.assertEqual(self.commands, [])
                self.assertIn("Close its window", self.printed.getvalue())

    def test_gives_up_while_photo_lab_stays_open(self):
        self.tools()
        self.running_until(float("inf"))
        with self.assertRaisesRegex(RuntimeError, "still open"):
            deploy.close_windows()

    def test_a_hyprland_that_cannot_be_asked_counts_as_none(self):
        self.hyprland([])

        def fail(*command):
            raise subprocess.CalledProcessError(1, command)
        self.patch(deploy, "output", fail)
        self.assertIsNone(deploy.hyprland_windows())

    def test_closes_the_windows_on_hyprland(self):
        self.hyprland([{"pid": 42, "address": "0xa"}, {"pid": 7, "address": "0xb"}])
        self.running_until(1)
        deploy.close_windows()
        self.assertEqual(self.commands, [("hyprctl", "dispatch", "closewindow", "address:0xa")])

    def test_refuses_a_process_without_a_window_on_hyprland(self):
        self.hyprland([{"pid": 7, "address": "0xb"}])
        self.running_until(float("inf"))
        with self.assertRaisesRegex(RuntimeError, "Close the running Photo Lab process"):
            deploy.close_windows()
        self.assertEqual(self.commands, [])

    def test_reopens_without_hyprland(self):
        self.tools("systemd-run")
        self.no_hyprctl()
        self.running_until(float("inf"))
        deploy.reopen(self.executable)
        self.assertEqual([command[0] for command in self.commands], ["systemd-run"])
        self.assertEqual(self.commands[0][-2:], (str(self.executable), "open"))

    def test_reopens_without_systemd(self):
        self.tools()
        self.running_until(float("inf"))
        started = []
        self.patch(deploy.subprocess, "Popen", lambda command, **options: started.append((command, options)))
        deploy.reopen(self.executable)
        self.assertEqual(self.commands, [])
        self.assertEqual(started[0][0], [str(self.executable), "open"])
        self.assertTrue(started[0][1]["start_new_session"])

    def test_waits_for_the_reopened_window_on_hyprland(self):
        self.hyprland([])
        self.running_until(float("inf"))
        with self.assertRaisesRegex(RuntimeError, "did not start"):
            deploy.reopen(self.executable)


if __name__ == "__main__":
    unittest.main()
