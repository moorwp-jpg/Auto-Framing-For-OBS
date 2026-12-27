"""Publish a validated snapshot to the dedicated statistics ref only."""

import argparse
import base64
import os
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory

from project_stats import REPO, read_snapshot, require, validate

REF = "refs/heads/project-stats"
REMOTE = f"https://github.com/{REPO}.git"


def check_history(previous, current):
    for tag, release in previous["releases"].items():
        updated = current["releases"][tag]
        require(updated["published_at"] == release["published_at"] and
                updated["prerelease"] == release["prerelease"], "Release history changed")
        for name, count in release["packages"].items():
            require(updated["packages"][name] >= count, "Package downloads regressed")


def publish(directory, remote, token=None):
    files = read_snapshot(directory)
    current = validate(files)
    env = os.environ.copy()
    env.update(GIT_TERMINAL_PROMPT="0", GIT_AUTHOR_NAME="github-actions[bot]",
               GIT_AUTHOR_EMAIL="41898282+github-actions[bot]@users.noreply.github.com")
    env.update(GIT_COMMITTER_NAME=env["GIT_AUTHOR_NAME"], GIT_COMMITTER_EMAIL=env["GIT_AUTHOR_EMAIL"])
    if token:
        # Keep credentials out of the command line, local Git config and logs.
        auth = base64.b64encode(f"x-access-token:{token}".encode()).decode()
        env.update(GIT_CONFIG_COUNT="2", GIT_CONFIG_KEY_0="http.followRedirects", GIT_CONFIG_VALUE_0="false",
                   GIT_CONFIG_KEY_1="http.extraHeader", GIT_CONFIG_VALUE_1=f"Authorization: Basic {auth}")

    with TemporaryDirectory() as root:
        def git(*args, data=None):
            return subprocess.run(["git", *args], cwd=root, env=env, input=data, check=True,
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE).stdout

        git("init", "--bare", "--quiet")
        tip = git("ls-remote", "--refs", remote, REF)
        parent = []
        if tip:
            git("fetch", "--no-tags", "--depth=1", remote, REF)
            head = git("rev-parse", "FETCH_HEAD").decode().strip()
            require(tip == f"{head}\t{REF}\n".encode(), "Branch changed during fetch")
            entries = git("ls-tree", "--name-only", "-z", head).split(b"\0")[:-1]
            require(set(entries) == {name.encode() for name in files}, "Unexpected branch files")
            old = {name: git("cat-file", "blob", f"{head}:{name}") for name in files}
            check_history(validate(old, allow_legacy=True), current)
            if files == old:
                return False
            parent = ["-p", head]

        # Build one complete tree without checking out any remote files.
        entries = []
        for name, content in sorted(files.items()):
            blob = git("hash-object", "-w", "--stdin", data=content).strip()
            entries.append(b"100644 blob " + blob + b"\t" + name.encode() + b"\n")
        tree = git("mktree", data=b"".join(entries)).decode().strip()
        commit = git("commit-tree", tree, *parent, "-m", "Refresh public project statistics").decode().strip()
        git("push", remote, f"{commit}:{REF}")
        return True


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", type=Path)
    args = parser.parse_args()
    token = os.getenv("GITHUB_TOKEN")
    if not token or os.getenv("GITHUB_REPOSITORY") != REPO or (
            os.getenv("GITHUB_REF") != "refs/heads/main" and os.getenv("GITHUB_EVENT_NAME") != "release"):
        sys.exit("Publication requires the public main workflow and its token")
    try:
        changed = publish(args.directory, REMOTE, token)
    except subprocess.CalledProcessError as error:
        sys.exit(f"Git {error.cmd[1]} failed. Check branch rules and workflow permissions.")
    except (OSError, ValueError, TypeError, KeyError, AttributeError) as error:
        sys.exit(f"Publication stopped ({type(error).__name__})")
    print("Published snapshot" if changed else "No changes")


if __name__ == "__main__":
    main()
