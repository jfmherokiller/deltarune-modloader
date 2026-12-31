#!/usr/bin/env python3
"""Keep a game install on the latest deltarune-modloader GitHub release.

Every non-doc push to main publishes a release with the mod loader zip and the Runner Studio
zip. This installs the game-side files from both into a game folder whenever a newer release
exists:

  * framework files are replaced: version.dll, mods/native, mods/aurie, mods/tools, mods/plugins,
    the root README/LICENSE/VERSION, and Runner Studio's game bridge (mods/aurie/RunnerEditor.dll);
  * mods/tools/compiler is mirrored (files the release no longer ships are moved to the backup);
  * user files are never overwritten: mods/modloader.ini and mods/load_order.txt are only added
    when missing, and mod folders (including the release's example mods) are never touched;
  * nothing is touched while the game or its compiler is running (try again later);
  * every replaced or removed file is copied to <backup-dir>/<date>-autoupdate-<tag>/ first.

Usage:
  update_game_install.py [--game DIR] [--backup-dir DIR] [--force] [--dry-run] [--check]
  update_game_install.py --install-timer [--interval 10min]   # systemd --user timer
  update_game_install.py --remove-timer

Settings can also come from the environment (the systemd unit reads
~/.config/deltarune-modloader/autoupdate.conf): DR_GAME_DIR, DR_BACKUP_DIR, DR_REPO.
Only the Python standard library is used.
"""
from __future__ import annotations

import argparse
import datetime as dt
import fcntl
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import urllib.parse
import urllib.request
import zipfile
from pathlib import Path, PurePosixPath

REPO = os.environ.get("DR_REPO", "jfmherokiller/deltarune-modloader")
API_HOST = "api.github.com"
MARKER = "mods/.modloader-release"
LOADER_ASSET = "deltarune-modloader-{tag}.zip"
STUDIO_ASSET = "runner-studio-windows-x64-{tag}.zip"
# Paths (relative to the game folder) the updater owns and replaces.
FRAMEWORK_FILES = {"version.dll", "VERSION.txt", "MODLOADER_README.md", "LICENSE.txt"}
FRAMEWORK_DIRS = ("mods/native/", "mods/aurie/", "mods/tools/", "mods/plugins/")
MIRRORED_DIRS = ("mods/tools/compiler/",)
# Running processes that hold the install's files.
BUSY_PROCESSES = ("DELTARUNE.exe", "LooseModCompiler.exe")
UNIT = "deltarune-autoupdate"


def log(msg: str) -> None:
    print(f"[autoupdate] {msg}", flush=True)


def notify(summary: str, body: str) -> None:
    if shutil.which("notify-send") and os.environ.get("DBUS_SESSION_BUS_ADDRESS"):
        subprocess.run(["notify-send", "-a", "DELTARUNE mod loader", summary, body], check=False)


def default_game_dir() -> Path:
    home = Path.home()
    for base in (home / ".local/share/Steam", home / ".steam/steam"):
        candidate = base / "steamapps/common/DELTARUNE"
        if candidate.is_dir():
            return candidate
    return home / ".local/share/Steam/steamapps/common/DELTARUNE"


def http_get(url: str, accept: str = "application/octet-stream") -> bytes:
    req = urllib.request.Request(url, headers={"Accept": accept, "User-Agent": "deltarune-modloader-autoupdate"})
    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN")
    # The token is for the API only. Release assets redirect to a storage host, and urllib would
    # forward an ordinary header there.
    if token and urllib.parse.urlsplit(url).hostname == API_HOST:
        req.add_unredirected_header("Authorization", f"Bearer {token}")
    with urllib.request.urlopen(req, timeout=120) as response:
        return response.read()


def latest_release() -> dict:
    data = http_get(f"https://api.github.com/repos/{REPO}/releases/latest", "application/vnd.github+json")
    return json.loads(data)


def download_asset(release: dict, name: str) -> bytes:
    asset = next((a for a in release.get("assets", []) if a["name"] == name), None)
    if asset is None:
        raise RuntimeError(f"release {release['tag_name']} has no asset {name}")
    blob = http_get(asset["browser_download_url"])
    digest = asset.get("digest") or ""
    if digest.startswith("sha256:") and hashlib.sha256(blob).hexdigest() != digest[7:]:
        raise RuntimeError(f"{name}: sha256 mismatch")
    if len(blob) != asset.get("size", len(blob)):
        raise RuntimeError(f"{name}: size mismatch")
    with zipfile.ZipFile(io.BytesIO(blob)) as z:
        bad = z.testzip()
        if bad:
            raise RuntimeError(f"{name}: corrupt member {bad}")
    return blob


def busy_processes() -> list[str]:
    found = []
    for proc in Path("/proc").iterdir():
        if not proc.name.isdigit() or int(proc.name) == os.getpid():
            continue
        try:
            argv0 = (proc / "cmdline").read_bytes().split(b"\0", 1)[0].decode("utf-8", "replace")
        except OSError:
            continue
        for name in BUSY_PROCESSES:
            # The Windows process itself: argv[0] ends in the exe (not Steam/Proton wrappers
            # whose arguments merely mention it).
            if argv0.replace("\\", "/").lower().endswith("/" + name.lower()) or argv0.lower() == name.lower():
                found.append(f"{name} (pid {proc.name})")
    return found


def safe_rel(name: str) -> str | None:
    p = PurePosixPath(name.replace("\\", "/"))
    if p.is_absolute() or ".." in p.parts or not p.parts:
        return None
    return str(p)


class Plan:
    def __init__(self) -> None:
        self.write: dict[str, bytes] = {}      # rel path -> content (replace)
        self.add_missing: dict[str, bytes] = {}  # rel path -> content (only if absent)
        self.remove: list[str] = []


def owned(rel: str) -> bool:
    return rel in FRAMEWORK_FILES or rel.startswith(FRAMEWORK_DIRS)


def build_plan(game: Path, loader_zip: bytes, studio_zip: bytes | None) -> Plan:
    plan = Plan()
    with zipfile.ZipFile(io.BytesIO(loader_zip)) as z:
        for info in z.infolist():
            rel = safe_rel(info.filename)
            if rel is None or info.is_dir():
                continue
            data = z.read(info)
            if owned(rel) and not rel.endswith(".example"):
                plan.write[rel] = data
            elif len(PurePosixPath(rel).parts) > 2 and rel.startswith("mods/") and not owned(rel):
                continue  # a mod folder (the release's examples): mods are the user's
            else:
                # modloader.ini, *.example plugins: only when missing, the user's copy wins.
                plan.add_missing[rel] = data
    if studio_zip is not None:
        with zipfile.ZipFile(io.BytesIO(studio_zip)) as z:
            plan.write["mods/aurie/RunnerEditor.dll"] = z.read("runtime/RunnerEditor.dll")
    for mirrored in MIRRORED_DIRS:
        root = game / mirrored
        if not root.is_dir():
            continue
        shipped = {rel for rel in plan.write if rel.startswith(mirrored)}
        if not shipped:
            continue  # never empty a folder the release stopped shipping by accident
        for path in root.rglob("*"):
            if path.is_file():
                rel = path.relative_to(game).as_posix()
                if rel not in shipped:
                    plan.remove.append(rel)
    return plan


def replace_file(path: Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".new", dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as f:
            f.write(data)
        if path.exists():
            shutil.copymode(path, tmp)
        os.replace(tmp, path)  # atomic: a process still mapping the old file keeps its copy
    except BaseException:
        Path(tmp).unlink(missing_ok=True)
        raise


def apply_plan(game: Path, plan: Plan, backup: Path, dry_run: bool) -> tuple[int, int, int]:
    changed = added = removed = 0

    def back_up(rel: str) -> None:
        dest = backup / rel
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(game / rel, dest)

    for rel, data in sorted(plan.write.items()):
        path = game / rel
        if path.is_file() and path.read_bytes() == data:
            continue
        log(f"{'would replace' if path.exists() else 'would add'}: {rel}" if dry_run else
            f"{'replace' if path.exists() else 'add'}: {rel}")
        if not dry_run:
            if path.exists():
                back_up(rel)
            replace_file(path, data)
        changed += 1
    for rel, data in sorted(plan.add_missing.items()):
        path = game / rel
        if path.exists():
            continue
        log(f"{'would add' if dry_run else 'add'} (missing): {rel}")
        if not dry_run:
            replace_file(path, data)
        added += 1
    for rel in sorted(plan.remove):
        log(f"{'would remove' if dry_run else 'remove'} (no longer shipped): {rel}")
        if not dry_run:
            back_up(rel)
            (game / rel).unlink()
        removed += 1
    return changed, added, removed


def run_update(args: argparse.Namespace) -> int:
    game = Path(args.game).expanduser()
    if not (game / "DELTARUNE.exe").is_file() and not args.any_game:
        log(f"no DELTARUNE.exe in {game}; set --game or DR_GAME_DIR")
        return 2
    lock_path = game / "mods" / ".modloader-autoupdate.lock"
    lock_path.parent.mkdir(parents=True, exist_ok=True)
    with open(lock_path, "w") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            log("another update is running")
            return 0
        marker = game / MARKER
        installed = marker.read_text().strip() if marker.is_file() else "(none)"
        release = latest_release()
        tag = release["tag_name"]
        if installed == tag and not args.force:
            log(f"up to date ({tag})")
            return 0
        log(f"installed {installed}, latest {tag}")
        if args.check:
            return 10
        busy = [] if args.ignore_busy else busy_processes()
        if busy:
            log(f"skipping: game files in use by {', '.join(busy)}; will retry")
            return 0
        loader = download_asset(release, LOADER_ASSET.format(tag=tag))
        try:
            studio = download_asset(release, STUDIO_ASSET.format(tag=tag))
        except RuntimeError as error:
            log(f"Runner Studio bridge not updated: {error}")
            studio = None
        plan = build_plan(game, loader, studio)
        stamp = dt.datetime.now().strftime("%Y%m%d-%H%M%S")
        backup = Path(args.backup_dir).expanduser() / f"{stamp}-autoupdate-{tag}"
        # Re-check right before writing: the game may have started during the download.
        busy = [] if args.ignore_busy else busy_processes()
        if busy:
            log(f"skipping: game started during download ({', '.join(busy)}); will retry")
            return 0
        changed, added, removed = apply_plan(game, plan, backup, args.dry_run)
        if args.dry_run:
            log(f"dry run: {changed} to replace/add, {added} missing to add, {removed} to remove")
            return 0
        if backup.exists():
            (backup / "README.txt").write_text(
                f"Files replaced or removed in {game} when updating {installed} -> {tag}.\n"
                "Restore by copying this folder's contents (except this README) back over the game folder.\n")
        replace_file(marker, (tag + "\n").encode())
        summary = f"{changed} replaced/added, {added} new, {removed} removed"
        log(f"installed {tag}: {summary}" + (f"; backup {backup}" if backup.exists() else ""))
        notify(f"Mod loader updated to {tag}", summary)
        return 0


def systemctl(*argv: str) -> None:
    subprocess.run(["systemctl", "--user", *argv], check=True)


def install_timer(args: argparse.Namespace) -> int:
    unit_dir = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config")) / "systemd/user"
    conf_dir = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config")) / "deltarune-modloader"
    unit_dir.mkdir(parents=True, exist_ok=True)
    conf_dir.mkdir(parents=True, exist_ok=True)
    conf = conf_dir / "autoupdate.conf"
    if not conf.exists():
        conf.write_text(f"DR_GAME_DIR={Path(args.game).expanduser()}\nDR_BACKUP_DIR={Path(args.backup_dir).expanduser()}\n")
        log(f"wrote {conf}")
    script = Path(__file__).resolve()
    (unit_dir / f"{UNIT}.service").write_text(
        "[Unit]\nDescription=Install the latest deltarune-modloader release into the game\n"
        "After=network-online.target\nWants=network-online.target\n\n"
        f"[Service]\nType=oneshot\nEnvironmentFile=-{conf}\n"
        f"ExecStart={sys.executable} {script}\nNice=10\n")
    (unit_dir / f"{UNIT}.timer").write_text(
        "[Unit]\nDescription=Check for deltarune-modloader releases\n\n"
        f"[Timer]\nOnBootSec=3min\nOnUnitActiveSec={args.interval}\nPersistent=true\n\n"
        "[Install]\nWantedBy=timers.target\n")
    systemctl("daemon-reload")
    systemctl("enable", "--now", f"{UNIT}.timer")
    log(f"enabled {UNIT}.timer (every {args.interval}); logs: journalctl --user -u {UNIT}")
    return 0


def remove_timer(_: argparse.Namespace) -> int:
    unit_dir = Path(os.environ.get("XDG_CONFIG_HOME", Path.home() / ".config")) / "systemd/user"
    subprocess.run(["systemctl", "--user", "disable", "--now", f"{UNIT}.timer"], check=False)
    for suffix in (".service", ".timer"):
        (unit_dir / f"{UNIT}{suffix}").unlink(missing_ok=True)
    systemctl("daemon-reload")
    log("removed the timer (settings in ~/.config/deltarune-modloader kept)")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    parser.add_argument("--game", default=os.environ.get("DR_GAME_DIR") or str(default_game_dir()))
    parser.add_argument("--backup-dir", default=os.environ.get("DR_BACKUP_DIR") or str(Path.home() / "DeltaRune-backups"))
    parser.add_argument("--force", action="store_true", help="reinstall even if the marker matches")
    parser.add_argument("--dry-run", action="store_true", help="show what would change")
    parser.add_argument("--check", action="store_true", help="exit 10 if an update is available")
    parser.add_argument("--any-game", action="store_true", help=argparse.SUPPRESS)  # tests
    parser.add_argument("--ignore-busy", action="store_true", help=argparse.SUPPRESS)  # tests on a copy
    parser.add_argument("--install-timer", action="store_true")
    parser.add_argument("--remove-timer", action="store_true")
    parser.add_argument("--interval", default="10min")
    args = parser.parse_args()
    try:
        if args.install_timer:
            return install_timer(args)
        if args.remove_timer:
            return remove_timer(args)
        return run_update(args)
    except Exception as error:  # noqa: BLE001 - report and let the timer retry
        log(f"error: {error}")
        return 1


if __name__ == "__main__":
    sys.exit(main())
