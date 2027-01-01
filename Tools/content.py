"""Keep game content that must not be in Git (extracted cars and tracks) on Google Drive.

Usage:
    python Tools/content.py [--project DIR] status
    python Tools/content.py [--project DIR] pull [--force] [PACK...]
    python Tools/content.py [--project DIR] push [PACK...]

A pack is a directory such as Assets/Tracks/Daytona. It holds the files Git ignores there;
those Git tracks (vehicle.json) stay out of it. <project>/content.json, which is committed,
names the hash of each pack, and the storage keeps every version under its hash, so a branch
or an old commit always gets the files it was made with.

pull downloads what differs from content.json; push uploads what changed here and updates
content.json, to be committed. Without a PACK both take all of content.json; naming a new
directory in push adds it. pull never replaces files changed here without --force.

The storage is an rclone path (https://rclone.org/drive/), "remote" in content.json; the
environment variable FOX_CONTENT_REMOTE overrides it.
"""

import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zlib
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


class ContentError(Exception):
    pass


def find_project():
    """The project at or above the working directory."""
    for directory in (Path.cwd(), *Path.cwd().parents):
        if (directory / "project.json").is_file():
            return directory
    raise ContentError("no project.json here or above; use --project DIR")


def hash_file(path):
    with open(path, "rb") as file:
        digest = hashlib.sha256()
        while block := file.read(1 << 20):
            digest.update(block)
    return digest.hexdigest()


def hash_files(root, names):
    """One hash of the names and contents of `names`, relative to `root`; None without files."""
    if not names:
        return None
    with ThreadPoolExecutor() as pool:
        hashes = list(pool.map(lambda name: hash_file(root / name), names))
    listing = "".join(f"{name}\0{digest}\n" for name, digest in zip(names, hashes))
    return hashlib.sha256(listing.encode()).hexdigest()


def list_files(root):
    # Links count as what they point to: a checkout may share files with another.
    return sorted((Path(directory) / file).relative_to(root).as_posix()
                  for directory, _, files in os.walk(root, followlinks=True) for file in files)


def rclone(*args, capture=False):
    try:
        return subprocess.run(["rclone", *args], check=True, text=True, encoding="utf-8",
                              stdout=subprocess.PIPE if capture else None).stdout
    except FileNotFoundError:
        raise ContentError("rclone is not installed: see docs/Assets.md (Content storage)") from None
    except subprocess.CalledProcessError as error:
        raise ContentError(f"rclone {args[0]} failed (exit code {error.returncode})") from None


class Content:
    def __init__(self, project):
        self.project = project.resolve()
        self.manifest_path = self.project / "content.json"
        self.cache = self.project / "Cache" / "Content"
        # The version of each pack last pulled or pushed here, which tells an outdated pack from an edited one.
        self.synced_path = self.cache / "synced.json"
        if not self.manifest_path.is_file():
            raise ContentError(f"{self.manifest_path} does not exist")
        self.manifest = json.loads(self.manifest_path.read_text(encoding="utf-8"))
        self.packs = self.manifest["packs"]
        self.synced = json.loads(self.synced_path.read_text(encoding="utf-8")) if self.synced_path.is_file() else {}
        self.remote = os.environ.get("FOX_CONTENT_REMOTE") or self.manifest["remote"]

    def pack_name(self, text):
        """The project-relative name of a pack given relative to the project or the working directory."""
        name = text.replace("\\", "/").strip("/")
        if not name.startswith("Assets/"):
            # Not resolved: a pack may be a link into another checkout.
            name = Path(os.path.relpath(os.path.abspath(text), self.project)).as_posix()
        if ".." in name.split("/") or len(name.split("/")) < 3 or not name.startswith("Assets/"):
            raise ContentError(f"'{text}' is not a pack directory such as Assets/Tracks/Daytona")
        return name

    def local_files(self, name):
        root = self.project / name
        files = list_files(root) if root.is_dir() else []
        if not files:
            return []
        # Exit code 1: none is ignored.
        result = subprocess.run(["git", "-C", str(self.project), "check-ignore", "-z", "--stdin"],
                                input="\0".join(f"{name}/{file}" for file in files).encode(), capture_output=True)
        if result.returncode > 1:
            raise ContentError(f"git check-ignore failed: {result.stderr.decode(errors='replace').strip()}")
        return [path[len(name) + 1:] for path in result.stdout.decode().split("\0") if path]

    def state(self, name, local):
        wanted = self.packs.get(name, {}).get("hash")
        if local == wanted:
            return "up to date"
        if wanted is None:
            return "not in storage"
        if local is None:
            return "missing"
        return "outdated" if local == self.synced.get(name) else "changed here"

    def archive(self, name, digest):
        return f"{self.remote.rstrip('/')}/{name}/{digest}.tar.gz"

    def mark_synced(self, name, digest):
        self.synced[name] = digest
        self.cache.mkdir(parents=True, exist_ok=True)
        self.synced_path.write_text(json.dumps(self.synced, indent=2) + "\n", encoding="utf-8")

    def status(self):
        names = set(self.packs)
        for parent in {Path(name).parent.as_posix() for name in self.packs}:
            directory = self.project / parent
            if directory.is_dir():
                names |= {f"{parent}/{child.name}" for child in directory.iterdir() if child.is_dir()}
        for name in sorted(names):
            local = hash_files(self.project / name, self.local_files(name))
            if local or name in self.packs:
                size = f"{self.packs[name]['bytes'] / 1e6:8.0f} MB" if name in self.packs else " " * 11
                print(f"{self.state(name, local):15}{size}  {name}")

    def pull(self, names, force):
        kept = []
        for name in names:
            if name not in self.packs:
                raise ContentError(f"{name} is not in {self.manifest_path.name}")
            wanted = self.packs[name]["hash"]
            files = self.local_files(name)
            local = hash_files(self.project / name, files)
            state = self.state(name, local)
            if state == "up to date":
                self.mark_synced(name, wanted)
                print(f"up to date  {name}")
                continue
            if state == "changed here" and not force:
                kept.append(name)
                continue
            print(f"pulling     {name} ({self.packs[name]['bytes'] / 1e6:.0f} MB)")
            self.cache.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(dir=self.cache) as temporary:
                archive, unpacked = Path(temporary) / "pack.tar.gz", Path(temporary) / "pack"
                rclone("copyto", "--progress", self.archive(name, wanted), str(archive))
                with tarfile.open(archive) as tar:
                    tar.extractall(unpacked, filter="data")
                received = list_files(unpacked)
                if hash_files(unpacked, received) != wanted:
                    raise ContentError(f"{name}: the stored archive does not match its hash; nothing was changed")
                for file in files:
                    (self.project / name / file).unlink()
                for file in received:
                    target = self.project / name / file
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.move(unpacked / file, target)
            self.mark_synced(name, wanted)
        if kept:
            raise ContentError("changed here, so left alone: " + ", ".join(kept) +
                               "\npush them, or pull with --force to replace them")

    def push(self, names, named):
        outdated = []
        for name in names:
            files = self.local_files(name)
            local = hash_files(self.project / name, files)
            state = self.state(name, local)
            if local is None:
                if named:
                    raise ContentError(f"{name} has no files that Git ignores")
                continue
            if state == "outdated":
                outdated.append(name)
                continue
            if state == "up to date":
                self.mark_synced(name, local)
                print(f"up to date  {name}")
                continue
            self.cache.mkdir(parents=True, exist_ok=True)
            with tempfile.TemporaryDirectory(dir=self.cache) as temporary:
                archive = Path(temporary) / "pack.tar.gz"
                with tarfile.open(archive, "w:gz", compresslevel=1, dereference=True) as tar:
                    for file in files:
                        tar.add(self.project / name / file, arcname=file)
                size = archive.stat().st_size
                print(f"pushing     {name} ({size / 1e6:.0f} MB)")
                rclone("copyto", "--progress", str(archive), self.archive(name, local))
            self.packs[name] = {"hash": local, "files": len(files), "bytes": size}
            self.manifest["packs"] = self.packs = dict(sorted(self.packs.items()))
            # After each pack, so an interrupted push keeps what it uploaded.
            self.manifest_path.write_text(json.dumps(self.manifest, indent=2) + "\n", encoding="utf-8", newline="\n")
            self.mark_synced(name, local)
        if outdated:
            raise ContentError("older than content.json, so not pushed: " + ", ".join(outdated) + "\npull them first")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--project", type=Path, help="project directory (default: the one at or above this directory)")
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("status", help="compare the packs here with content.json")
    pull = commands.add_parser("pull", help="download packs that are missing or outdated")
    pull.add_argument("--force", action="store_true", help="also replace packs changed here")
    push = commands.add_parser("push", help="upload packs that changed, and add new ones")
    for command in (pull, push):
        command.add_argument("packs", nargs="*", metavar="PACK", help="such as Assets/Tracks/Daytona")
    args = parser.parse_args()
    sys.stdout.reconfigure(line_buffering=True)  # in order with rclone's output

    try:
        content = Content(args.project or find_project())
        if args.command == "status":
            content.status()
            return 0
        names = [content.pack_name(pack) for pack in args.packs] or list(content.packs)
        if args.command == "pull":
            content.pull(names, args.force)
        else:
            content.push(names, bool(args.packs))
    except (ContentError, OSError, EOFError, zlib.error, tarfile.TarError) as error:
        print(f"content: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
