"""Build the public statistics snapshot from GitHub release metadata."""

import argparse
from datetime import datetime
from html import escape
import json
import os
from pathlib import Path
import re
import sys
from urllib.error import HTTPError
from urllib.request import HTTPRedirectHandler, Request, build_opener
from xml.etree import ElementTree

REPO = "moorwp-jpg/Auto-Framing-For-OBS"
REPO_ID = 1283326929
API = f"https://api.github.com/repos/{REPO}"
RELEASES = f"https://github.com/{REPO}/releases"
TAG = r"v(0|[1-9][0-9]{0,5})\.(0|[1-9][0-9]{0,5})\.(0|[1-9][0-9]{0,5})"
JSON_FILE = "stats.json"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def number(value):
    require(type(value) is int and 0 <= value < 2**53, "Invalid or unavailable integer")
    return value


def unique_id(record, seen):
    value = number(record["id"])
    require(value and value not in seen, "Missing or duplicate GitHub ID")
    seen.add(value)


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, *args):
        return None


def get(url, token):
    headers = {"Accept": "application/vnd.github+json", "X-GitHub-Api-Version": "2022-11-28"}
    if token:
        headers["Authorization"] = f"Bearer {token}"
    with build_opener(NoRedirect).open(Request(url, headers=headers), timeout=30) as response:
        require(response.status == 200, "Unexpected API status")
        return json.load(response), response.headers.get("Link", "")


def pages(token):
    # Only follow sequential pages on the fixed repository API endpoint.
    endpoint = f"{API}/releases?per_page=100"
    numeric = endpoint.replace(f"/repos/{REPO}/", f"/repositories/{REPO_ID}/")
    url = endpoint
    last_page = None
    for page in range(1, 101):
        records, links = get(url, token)
        require(isinstance(records, list) and len(records) <= 100, "Invalid releases page")
        yield from records
        # GitHub uses the numeric repository ID in Link headers.
        relations = {}
        for entry in links.split(",") if links else ():
            link = re.fullmatch(r'<([^>]+)>;\s*rel="(next|last|prev|first)"', entry.strip())
            require(link and link[2] not in relations, "Invalid pagination")
            target = re.fullmatch(rf"(?:{re.escape(endpoint)}|{re.escape(numeric)})(?:&page=([1-9][0-9]*))?",
                                  link[1])
            require(target, "Unexpected pagination URL")
            relations[link[2]] = int(target[1] or 1)
        require(relations.get("first", 1) == 1 and relations.get("prev", page - 1) == page - 1,
                "Invalid previous page")
        if "last" in relations:
            require(last_page in (None, relations["last"]), "Pagination changed during fetch")
            last_page = relations["last"]
        if last_page is not None:
            require(last_page >= page and ("next" in relations) == (last_page > page),
                    "Inconsistent final page")
        if "next" not in relations:
            require(len(records) < 100 or last_page == page or "prev" in relations, "Ambiguous full page")
            return
        require(records and relations["next"] == page + 1, "Unexpected next page")
        url = f"{endpoint}&page={page + 1}"
    raise ValueError("Too many releases pages")


def expected(tag):
    match = re.fullmatch(TAG, tag)
    require(match, "Invalid release tag")
    version = tuple(map(int, match.groups()))
    require(version >= (0, 1, 0), "Unsupported release layout")
    packages = {}
    for edition in ("cpu", "directml"):
        if edition == "directml" and version < (0, 3, 0):
            continue
        stem = f"obs-auto-framing-{tag}-windows-x64"
        if edition == "directml":
            stem += "-directml"
        packages[stem + ".zip"] = (edition, "zip")
        if version >= (0, 2, 0):
            packages[stem + "-installer.exe"] = (edition, "installer")
    return packages


def download_url(tag, name):
    return f"{RELEASES}/download/{tag}/{name}"


def validate_release(release):
    require(type(release["prerelease"]) is bool, "Missing prerelease flag")
    date = release["published_at"]
    require(re.fullmatch(r"[0-9]{4}-[0-9]{2}-[0-9]{2}T[0-9]{2}:[0-9]{2}:[0-9]{2}Z", date),
            "Invalid publication timestamp")
    datetime.strptime(date, "%Y-%m-%dT%H:%M:%SZ")
    return date


def release_record(release, asset_ids):
    tag = release["tag_name"]
    packages = expected(tag)
    require(release["html_url"] == f"{RELEASES}/tag/{tag}", "Invalid release URL")
    date = validate_release(release)
    names = set(packages) | {name + ".sha256" for name in packages}
    assets = release["assets"]
    require(isinstance(assets, list), "Invalid asset list")
    counts = {}
    for asset in assets:
        unique_id(asset, asset_ids)
        name = asset["name"]
        require(isinstance(name, str) and name, "Invalid asset name")
        if name not in names:
            require(not re.fullmatch(rf"obs-auto-framing-{TAG}-windows-x64(?:-directml)?"
                                     r"(?:-installer\.exe|\.zip)(?:\.sha256)?", name),
                    "Asset belongs to a different release or edition")
            continue
        require(asset["state"] == "uploaded" and asset["browser_download_url"] == download_url(tag, name),
                "Invalid asset state or URL")
        names.remove(name)
        if name in packages:
            counts[name] = number(asset["download_count"])
    require(not names, f"Incomplete package or checksum list for {tag}")
    return {"published_at": date, "prerelease": release["prerelease"], "packages": counts}


def summarize(stars, releases):
    totals = dict.fromkeys(("total", "cpu", "directml", "installer", "zip"), 0)
    previews = []
    for tag, release in releases.items():
        validate_release(release)
        packages = expected(tag)
        counts = release["packages"]
        require(set(counts) == set(packages), "Incomplete package counts")
        for name, (edition, kind) in packages.items():
            count = number(counts[name])
            totals[edition] += count
            totals[kind] += count
            totals["total"] += count
        release["total"] = sum(counts.values())
        if release["prerelease"]:
            previews.append((release["published_at"], tag))
    require(previews, "No published preview")
    date, tag = max(previews)
    current = {"version": tag, "published_at": date, "url": f"{RELEASES}/tag/{tag}", "packages": {}}
    for name, (edition, kind) in expected(tag).items():
        url = download_url(tag, name)
        current["packages"].setdefault(edition, {})[kind] = {"url": url, "sha256_url": url + ".sha256"}
    require(len(expected(tag)) == 4, "Current preview requires both editions")
    number(totals["total"])
    return {"schema_version": 1, "repository": REPO, "stars": number(stars),
            "downloads": totals, "releases": releases, "preview": current}


def collect(repo, records):
    require(repo["id"] == REPO_ID and repo["full_name"] == REPO and repo["private"] is False,
            "Unexpected repository")
    releases = {}
    release_ids, asset_ids = set(), set()
    for release in records:
        if release["draft"] is True:
            continue
        require(release["draft"] is False, "Missing draft flag")
        unique_id(release, release_ids)
        tag = release["tag_name"]
        require(tag not in releases, "Duplicate release")
        releases[tag] = release_record(release, asset_ids)
    return summarize(repo["stargazers_count"], releases)


def badge(label, value, color):
    title = f"{label}: {value}"
    require(re.fullmatch(r"[A-Za-z0-9 .:+,-]+", title), "Invalid badge text")
    left = 12 + 8 * len(label)
    right = 12 + 8 * len(value)
    svg = f'''<svg xmlns="http://www.w3.org/2000/svg" width="{left + right}" height="22" role="img" aria-labelledby="title">
  <title id="title">{escape(title)}</title>
  <rect width="{left + right}" height="22" fill="#30363d"/>
  <rect x="{left}" width="{right}" height="22" fill="{color}"/>
  <g fill="#fff" font-family="Verdana,DejaVu Sans,sans-serif" font-size="11" text-anchor="middle">
    <text x="{left / 2}" y="15">{escape(label)}</text>
    <text x="{left + right / 2}" y="15">{escape(value)}</text>
  </g>
</svg>
'''
    ElementTree.fromstring(svg)
    return svg.encode()


def render(data, *, legacy=False):
    # The original snapshot used one lowercase blue for every value.
    blue = "#0969da"
    return {
        JSON_FILE: (json.dumps(data, indent=2, sort_keys=True) + "\n").encode(),
        "downloads.svg": badge("Package downloads", f"{data['downloads']['total']:,}", blue if legacy else "#0F766E"),
        "preview.svg": badge("Preview", data["preview"]["version"], blue if legacy else "#946000"),
        "stars.svg": badge("GitHub stars", f"{data['stars']:,}", blue if legacy else "#8250DF"),
        "platform.svg": badge("Platform", "Windows x64", blue if legacy else "#0969DA"),
        "license.svg": badge("License", "GPL v2+", blue if legacy else "#216E39"),
    }


def validate(files, *, allow_legacy=False):
    require(JSON_FILE in files, "Missing statistics JSON")
    data = json.loads(files[JSON_FILE])
    require(isinstance(data, dict) and isinstance(data.get("releases"), dict) and "stars" in data,
            "Invalid statistics JSON")
    releases = {
        tag: {key: release[key] for key in ("published_at", "prerelease", "packages")}
        for tag, release in data["releases"].items()
    }
    canonical = summarize(data["stars"], releases)
    require(files == render(canonical) or (allow_legacy and files == render(canonical, legacy=True)),
            "Invalid statistics snapshot")
    return data


def read_snapshot(directory):
    files = {}
    for path in directory.iterdir():
        require(path.is_file() and not path.is_symlink(), "Unexpected snapshot entry")
        files[path.name] = path.read_bytes()
    return files


def generate(directory, token):
    repo, _ = get(API, token)
    files = render(collect(repo, pages(token)))
    validate(files)
    directory.mkdir(parents=True)
    for name, content in files.items():
        (directory / name).write_bytes(content)
    require(read_snapshot(directory) == files, "Snapshot write failed")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path, help="New output directory")
    args = parser.parse_args()
    try:
        generate(args.directory, os.getenv("GITHUB_TOKEN"))
    except HTTPError as error:
        error.close()
        sys.exit(f"GitHub API returned HTTP {error.code}")
    except (OSError, ValueError, TypeError, KeyError, AttributeError) as error:
        sys.exit(f"Statistics generation failed ({type(error).__name__})")


if __name__ == "__main__":
    main()
