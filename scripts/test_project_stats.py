"""Offline fixtures for the generator and a disposable local Git remote."""

from copy import deepcopy
import json
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch
from urllib.error import HTTPError, URLError
from xml.etree import ElementTree

import project_stats as stats
import publish_project_stats as publisher

REPO = {"id": stats.REPO_ID, "full_name": stats.REPO, "private": False, "stargazers_count": 4}


def release(tag, identifier, suffixes, date="2026-12-23T17:19:18Z", preview=True):
    assets = []
    for suffix in suffixes:
        name = f"obs-auto-framing-{tag}-windows-x64{suffix}"
        for filename in (name, name + ".sha256"):
            assets.append({"id": identifier * 100 + len(assets), "name": filename, "state": "uploaded",
                           "browser_download_url": f"{stats.RELEASES}/download/{tag}/{filename}",
                           "download_count": 3 if filename == name else 500})
    return {"id": identifier, "tag_name": tag, "html_url": f"{stats.RELEASES}/tag/{tag}",
            "draft": False, "prerelease": preview, "published_at": date, "assets": assets}


def fixtures():
    cpu = [".zip", "-installer.exe"]
    return [
        release("v0.1.0", 1, [".zip"]),
        release("v0.2.0", 2, cpu),
        release("v0.3.1", 3, cpu + ["-directml.zip", "-directml-installer.exe"]),
    ]


class GeneratorTests(unittest.TestCase):
    def test_history_and_exclusions(self):
        records = fixtures()
        for index, name in enumerate(["source.zip", "debug.pdb", "plugin.exe", "other.zip"]):
            records[0]["assets"].append({"id": 900 + index, "name": name, "download_count": 400})
        records.append({"draft": True})
        data = stats.collect(REPO, records)
        self.assertEqual(data["downloads"], {"total": 21, "cpu": 15, "directml": 6,
                                            "installer": 9, "zip": 12})
        self.assertEqual({k: v["total"] for k, v in data["releases"].items()},
                         {"v0.1.0": 3, "v0.2.0": 6, "v0.3.1": 12})
        self.assertEqual(data["preview"]["version"], "v0.3.1")
        self.assertEqual(data["preview"]["url"], stats.RELEASES + "/tag/v0.3.1")
        self.assertEqual(data["preview"]["published_at"], records[2]["published_at"])
        urls = {url for group in data["preview"]["packages"].values() for pair in group.values()
                for url in pair.values()}
        self.assertEqual(urls, {asset["browser_download_url"] for asset in records[2]["assets"]})

    def test_latest_published_preview(self):
        records = fixtures()
        records.append(release("v1.0.0", 4, [".zip", "-installer.exe", "-directml.zip",
                                             "-directml-installer.exe"], "2026-12-30T10:10:00Z", False))
        records[2]["published_at"] = "2026-10-02T00:00:00Z"
        records[0]["published_at"] = records[1]["published_at"] = "2026-01-01T00:00:00Z"
        self.assertEqual(stats.collect(REPO, records)["preview"]["version"], "v0.3.1")
        records[3]["prerelease"] = True
        self.assertEqual(stats.collect(REPO, records)["preview"]["version"], "v1.0.0")

    def test_zero_and_unavailable(self):
        records = fixtures()
        for record in records:
            for asset in record["assets"]:
                asset["download_count"] = 0
        self.assertEqual(stats.collect(REPO, records)["downloads"]["total"], 0)
        for value in (None, -1, 1.2, "0", False):
            with self.subTest(value=value), self.assertRaises(ValueError):
                records[0]["assets"][0]["download_count"] = value
                stats.collect(REPO, records)
        del records[0]["assets"][0]["download_count"]
        with self.assertRaises(KeyError):
            stats.collect(REPO, records)

    def test_malformed_api_data(self):
        for field, value in (("draft", None), ("prerelease", 0), ("published_at", "2026-02-30T12:00:00Z"),
                             ("tag_name", "v0.3.1/../"), ("html_url", "https://example.org"), ("assets", None)):
            with self.subTest(field=field), self.assertRaises(ValueError):
                records = fixtures()
                records[-1][field] = value
                stats.collect(REPO, records)
        for field, value in (("state", "new"), ("browser_download_url", "https://example.org"),
                             ("name", "obs-auto-framing-v0.3.0-windows-x64.zip")):
            with self.subTest(field=field), self.assertRaises(ValueError):
                records = fixtures()
                records[-1]["assets"][0][field] = value
                stats.collect(REPO, records)
        for field, value in (("private", True), ("full_name", "other/repo"), ("stargazers_count", None)):
            with self.subTest(field=field), self.assertRaises(ValueError):
                stats.collect({**REPO, field: value}, fixtures())
        with self.assertRaises(ValueError):
            stats.collect(REPO, [])

    def test_missing_and_duplicate_assets(self):
        for index in range(8):
            with self.subTest(index=index), self.assertRaises(ValueError):
                records = fixtures()
                del records[-1]["assets"][index]
                stats.collect(REPO, records)
        records = fixtures()
        with self.assertRaises(ValueError):
            stats.collect(REPO, records + [records[0]])
        duplicate = deepcopy(records[-1]["assets"][0])
        records[-1]["assets"].append(duplicate)
        with self.assertRaises(ValueError):
            stats.collect(REPO, records)
        duplicate["id"] = 999
        with self.assertRaises(ValueError):
            stats.collect(REPO, records)

    def test_pagination(self):
        endpoint = stats.API + "/releases?per_page=100"
        with patch.object(stats, "get", side_effect=[
                (fixtures()[:1], f'<{endpoint}&page=2>; rel="next"'), (fixtures()[1:], "")]) as fetch:
            self.assertEqual(list(stats.pages("token")), fixtures())
            fetch.assert_called_with(endpoint + "&page=2", "token")
        numeric = endpoint.replace(f"/repos/{stats.REPO}/", f"/repositories/{stats.REPO_ID}/")
        links = f'<{numeric}&page=2>; rel="next", <{numeric}&page=2>; rel="last"'
        with patch.object(stats, "get", side_effect=[(fixtures()[:1], links), (fixtures()[1:], "")]):
            self.assertEqual(list(stats.pages("token")), fixtures())
        for link in ('<https://example.org>; rel="next"', f'<{endpoint}&page=3>; rel="next"', "bad",
                     links.replace(str(stats.REPO_ID), "999"), links + ", broken"):
            with self.subTest(link=link), patch.object(stats, "get", return_value=(fixtures(), link)):
                with self.assertRaises(ValueError):
                    list(stats.pages("token"))

    def test_full_page_pagination(self):
        endpoint = stats.API + "/releases?per_page=100"
        first = [{"id": i} for i in range(100)]
        second = [{"id": i} for i in range(100, 200)]
        last = f'<{endpoint}&page=2>; rel="last"'
        next_page = f'<{endpoint}&page=2>; rel="next"'
        previous = f'<{endpoint}&page=1>; rel="prev"'
        for links in ("", last, f'<{endpoint}&page=1>; rel="last", ' + next_page):
            with self.subTest(links=links), patch.object(stats, "get", return_value=(first, links)):
                with self.assertRaises(ValueError):
                    list(stats.pages("token"))
        with patch.object(stats, "get", side_effect=[(first, next_page + ", " + last), (second, previous)]):
            self.assertEqual(list(stats.pages("token")), first + second)
        with patch.object(stats, "get", side_effect=[(first, next_page + ", " + last), (second, next_page)]):
            with self.assertRaises(ValueError):
                list(stats.pages("token"))

    def test_generate_only_to_new_directory(self):
        with TemporaryDirectory() as root, patch.object(stats, "get", return_value=(REPO, "")) as fetch:
            directory = Path(root) / "snapshot"
            fetch.side_effect = [(REPO, ""), (fixtures(), "")] * 2
            stats.generate(directory, "token")
            files = stats.read_snapshot(directory)
            self.assertEqual(stats.validate(files), stats.collect(REPO, fixtures()))
            with self.assertRaises(FileExistsError):
                stats.generate(directory, "token")
            self.assertEqual(files, stats.read_snapshot(directory))

    def test_request_authentication(self):
        with patch.object(stats, "build_opener") as opener:
            response = opener.return_value.open.return_value.__enter__.return_value
            response.status = 200
            response.read.return_value = b"{}"
            stats.get(stats.API, "fixture-token")
            request = opener.return_value.open.call_args.args[0]
            self.assertEqual(request.get_header("Authorization"), "Bearer fixture-token")
            self.assertIsNone(stats.NoRedirect().redirect_request())

    def test_api_failures_preserve_snapshot(self):
        with TemporaryDirectory() as root:
            previous = Path(root) / "existing"
            previous.mkdir()
            (previous / "stats.json").write_bytes(b"previous")
            for error in [HTTPError(stats.API, code, "error", None, None) for code in (403, 429, 500)] + [
                    URLError("offline"), TimeoutError()]:
                if isinstance(error, HTTPError):
                    self.addCleanup(error.close)
                with self.subTest(error=error), patch.object(stats, "get", side_effect=[(REPO, ""), error]):
                    with self.assertRaises(type(error)):
                        stats.generate(previous, "token")
                    self.assertEqual((previous / "stats.json").read_bytes(), b"previous")

    def test_deterministic_valid_files(self):
        data = stats.collect(REPO, fixtures())
        files = stats.render(data)
        self.assertEqual(files, stats.render(stats.collect(REPO, reversed(fixtures()))))
        self.assertEqual(stats.validate(files), data)
        self.assertEqual(json.loads(files["stats.json"])["schema_version"], 1)
        self.assertEqual(len(files), 6)
        for name, content in files.items():
            if name.endswith(".svg"):
                svg = ElementTree.fromstring(content)
                self.assertTrue(svg.find("{http://www.w3.org/2000/svg}title").text)
                self.assertNotIn(b"<script", content)
                self.assertNotIn(b"href=", content)
        with self.assertRaises(ValueError):
            stats.badge("Label", "<script>", "#0969DA")

    def test_palette_and_legacy_validation(self):
        files = stats.render(stats.collect(REPO, fixtures()))
        palette = {"downloads.svg": "#0F766E", "preview.svg": "#946000", "stars.svg": "#8250DF",
                   "platform.svg": "#0969DA", "license.svg": "#216E39"}
        old = files.copy()
        for name, color in palette.items():
            svg = ElementTree.fromstring(files[name])
            self.assertEqual([rect.get("fill") for rect in svg[:][1:3]], ["#30363d", color])
            old[name] = files[name].replace(color.encode(), b"#0969da")
        self.assertEqual(stats.validate(old, allow_legacy=True), stats.validate(files))
        with self.assertRaises(ValueError):
            stats.validate(old)
        for content in (files["stars.svg"], old["stars.svg"] + b" ", b"<svg>"):
            with self.assertRaises(ValueError):
                stats.validate(dict(old, **{"stars.svg": content}), allow_legacy=True)


class PublicationTests(unittest.TestCase):
    def setUp(self):
        tmp = TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.remote = str(self.root / "remote")
        subprocess.run(["git", "init", "--bare", "--quiet", self.remote], check=True)
        self.directory = self.root / "snapshot"
        self.directory.mkdir()
        self.records = fixtures()
        self.write_files()

    def write_files(self):
        files = stats.render(stats.collect(REPO, self.records))
        for name, content in files.items():
            (self.directory / name).write_bytes(content)

    def tip(self):
        return subprocess.check_output(["git", "ls-remote", "--refs", self.remote])

    def test_legacy_migration_and_no_change(self):
        data = stats.collect(REPO, self.records)
        with patch.object(stats, "render", return_value=stats.render(data, legacy=True)):
            self.write_files()
            self.assertTrue(publisher.publish(self.directory, self.remote))
        original = self.tip()
        with self.assertRaises(ValueError):
            publisher.publish(self.directory, self.remote)
        self.write_files()
        self.assertTrue(publisher.publish(self.directory, self.remote))
        migrated = self.tip()
        self.assertNotEqual(original, migrated)
        self.assertFalse(publisher.publish(self.directory, self.remote))
        self.assertEqual(self.tip(), migrated)
        parent = subprocess.check_output(["git", "-C", self.remote, "rev-parse", publisher.REF + "^"])
        self.assertEqual(parent.strip(), original.split()[0])

    def test_initial_update_and_no_change(self):
        self.assertTrue(publisher.publish(self.directory, self.remote))
        original = self.tip()
        self.assertEqual(original.split()[1:], [publisher.REF.encode()])
        self.assertFalse(publisher.publish(self.directory, self.remote))
        self.assertEqual(original, self.tip())
        self.records[0]["assets"][0]["download_count"] += 1
        self.write_files()
        self.assertTrue(publisher.publish(self.directory, self.remote))
        self.assertNotEqual(original, self.tip())
        tree = subprocess.check_output(["git", "-C", self.remote, "ls-tree", "--name-only", publisher.REF])
        self.assertEqual(set(tree.decode().splitlines()), set(stats.read_snapshot(self.directory)))

    def test_invalid_and_regressing_snapshot(self):
        publisher.publish(self.directory, self.remote)
        original = self.tip()
        for name in ("stats.json", "stars.svg"):
            (self.directory / name).write_bytes(b"{}")
            with self.assertRaises(ValueError):
                publisher.publish(self.directory, self.remote)
            self.write_files()
        self.records[0]["assets"][0]["download_count"] = 0
        self.records[1]["assets"][0]["download_count"] = 50
        self.write_files()
        with self.assertRaises(ValueError):
            publisher.publish(self.directory, self.remote)
        self.records.pop(0)
        self.write_files()
        with self.assertRaises(KeyError):
            publisher.publish(self.directory, self.remote)
        self.assertEqual(original, self.tip())

    def test_racing_push_does_not_overwrite_winner(self):
        publisher.publish(self.directory, self.remote)
        self.records[0]["assets"][0]["download_count"] += 1
        self.write_files()
        run = subprocess.run
        winner = []

        def race(args, **kwargs):
            if args[1] == "push":
                self.records[0]["assets"][0]["download_count"] += 1
                self.write_files()
                with patch.object(subprocess, "run", run):
                    publisher.publish(self.directory, self.remote)
                    winner.append(self.tip())
            return run(args, **kwargs)

        with patch.object(subprocess, "run", race), self.assertRaises(subprocess.CalledProcessError):
            publisher.publish(self.directory, self.remote)
        self.assertEqual(self.tip(), winner[0])


if __name__ == "__main__":
    unittest.main()
