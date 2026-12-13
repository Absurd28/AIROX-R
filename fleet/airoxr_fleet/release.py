# SPDX-License-Identifier: Apache-2.0
"""Releases as a TUF repository (python-tuf), and their verification by the fleet server.

A release is one firmware image per kind of robot ("linux": the Linux rover's
base_controller for apps/update_agent; "nano": the ESP32-S3 rover's
MCUboot-signed image), all with one version. The repository is a directory:

    <repo>/metadata/1.root.json, targets.json, snapshot.json, timestamp.json
    <repo>/targets/<kind>/<version>       target paths "<kind>/<version>"

Each target carries custom metadata {"kind", "version"}. Adding a release
re-signs targets, snapshot and timestamp with versions one higher, so a fleet
server that keeps its trusted metadata refuses an older repository (rollback).
The keys (root, targets, snapshot, timestamp; Ed25519, PEM) live in a keys
directory given by whoever makes releases, never in this repository.

The fleet server verifies with python-tuf's client (ngclient) against the
root it was given when the fleet was set up: signatures and thresholds,
expiry, versions, and each image's length and SHA-256. Anything else is
refused before any robot is asked to install.
"""
from __future__ import annotations

import hashlib
import shutil
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Callable, Iterator
from urllib.parse import unquote, urlparse

from cryptography.hazmat.primitives.serialization import load_pem_private_key
from securesystemslib.signer import CryptoSigner
from tuf.api import exceptions
from tuf.api.metadata import (Metadata, MetaFile, Root, Snapshot, TargetFile, Targets,
                              Timestamp)
from tuf.api.serialization.json import JSONSerializer
from tuf.ngclient import FetcherInterface, Updater

ROLES = ("root", "targets", "snapshot", "timestamp")
KINDS = ("linux", "nano")
ROOT_DAYS = 365
TARGETS_DAYS = 90
SNAPSHOT_DAYS = 30
TIMESTAMP_DAYS = 7


class ReleaseError(Exception):
    """The release could not be made, or did not verify."""


def _now() -> datetime:
    return datetime.now(timezone.utc).replace(microsecond=0)


def _write(md: Metadata, path: Path) -> None:
    md.to_file(str(path), serializer=JSONSerializer(compact=False))


# ---- keys -------------------------------------------------------------------

def make_keys(keys_dir: Path) -> dict[str, CryptoSigner]:
    """A new Ed25519 key per role in keys_dir (refuses to overwrite one)."""
    keys_dir.mkdir(parents=True, exist_ok=True)
    signers = {}
    for role in ROLES:
        path = keys_dir / f"{role}.pem"
        if path.exists():
            raise ReleaseError(f"{path} exists; not replacing a key")
        signer = CryptoSigner.generate_ed25519()
        path.write_bytes(signer.private_bytes)
        path.chmod(0o600)
        signers[role] = signer
    return signers


def load_keys(keys_dir: Path) -> dict[str, CryptoSigner]:
    signers = {}
    for role in ROLES:
        path = keys_dir / f"{role}.pem"
        try:
            signers[role] = CryptoSigner(load_pem_private_key(path.read_bytes(), password=None))
        except (OSError, ValueError) as e:
            raise ReleaseError(f"cannot read the {role} key {path}: {e}") from e
    return signers


# ---- the repository ---------------------------------------------------------

def init_repo(repo: Path, signers: dict[str, CryptoSigner]) -> Path:
    """An empty repository signed by these keys. Returns root.json's path: the
    trust anchor to give the fleet server."""
    meta = repo / "metadata"
    (repo / "targets").mkdir(parents=True, exist_ok=True)
    meta.mkdir(parents=True, exist_ok=True)
    if (meta / "1.root.json").exists():
        raise ReleaseError(f"{repo} already has a repository")
    now = _now()
    root = Metadata(Root(expires=now + timedelta(days=ROOT_DAYS), consistent_snapshot=False))
    for role in ROLES:
        root.signed.add_key(signers[role].public_key, role)
    root.sign(signers["root"])
    _write(root, meta / "1.root.json")
    targets = Metadata(Targets(expires=now + timedelta(days=TARGETS_DAYS)))
    targets.sign(signers["targets"])
    _write(targets, meta / "targets.json")
    snapshot = Metadata(Snapshot(expires=now + timedelta(days=SNAPSHOT_DAYS),
                                 meta={"targets.json": MetaFile(version=targets.signed.version)}))
    snapshot.sign(signers["snapshot"])
    _write(snapshot, meta / "snapshot.json")
    timestamp = Metadata(Timestamp(expires=now + timedelta(days=TIMESTAMP_DAYS),
                                   snapshot_meta=MetaFile(version=snapshot.signed.version)))
    timestamp.sign(signers["timestamp"])
    _write(timestamp, meta / "timestamp.json")
    return meta / "1.root.json"


def add_release(repo: Path, signers: dict[str, CryptoSigner], version: str,
                images: dict[str, Path], timestamp_expires: datetime | None = None) -> None:
    """Add one image per kind under this version and re-sign targets, snapshot
    and timestamp. timestamp_expires: for checks that need an expired one."""
    if not version or "/" in version:
        raise ReleaseError(f"bad version {version!r}")
    unknown = set(images) - set(KINDS)
    if unknown:
        raise ReleaseError(f"unknown kind(s) {sorted(unknown)}; kinds are {', '.join(KINDS)}")
    meta = repo / "metadata"
    now = _now()
    targets = Metadata.from_file(str(meta / "targets.json"))
    for kind, src in images.items():
        path = f"{kind}/{version}"
        if path in targets.signed.targets:
            raise ReleaseError(f"{path} is already released")
        dest = repo / "targets" / kind / version
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dest)
        tf = TargetFile.from_file(path, str(dest), ["sha256"])
        tf.unrecognized_fields["custom"] = {"kind": kind, "version": version}
        targets.signed.targets[path] = tf
    targets.signed.version += 1
    targets.signed.expires = now + timedelta(days=TARGETS_DAYS)
    targets.sign(signers["targets"])
    _write(targets, meta / "targets.json")
    snapshot = Metadata.from_file(str(meta / "snapshot.json"))
    snapshot.signed.meta["targets.json"] = MetaFile(version=targets.signed.version)
    snapshot.signed.version += 1
    snapshot.signed.expires = now + timedelta(days=SNAPSHOT_DAYS)
    snapshot.sign(signers["snapshot"])
    _write(snapshot, meta / "snapshot.json")
    timestamp = Metadata.from_file(str(meta / "timestamp.json"))
    timestamp.signed.snapshot_meta = MetaFile(version=snapshot.signed.version)
    timestamp.signed.version += 1
    timestamp.signed.expires = timestamp_expires or now + timedelta(days=TIMESTAMP_DAYS)
    timestamp.sign(signers["timestamp"])
    _write(timestamp, meta / "timestamp.json")


# ---- verification (the fleet server) -----------------------------------------

class LocalFetcher(FetcherInterface):
    """Serves file:// URLs to python-tuf's client: a repository on this computer."""

    def _fetch(self, url: str) -> Iterator[bytes]:
        parsed = urlparse(url)
        if parsed.scheme != "file":
            raise exceptions.DownloadError(f"not a file URL: {url}")
        path = Path(unquote(parsed.path))
        if not path.is_file():
            raise exceptions.DownloadHTTPError(f"{path} not found", 404)
        return iter([path.read_bytes()])


@dataclass
class Image:
    kind: str
    version: str
    path: Path      # the verified copy
    sha256: str     # hex
    length: int

    def data(self) -> bytes:
        return self.path.read_bytes()


def _file_url(path: Path) -> str:
    return path.resolve().as_uri() + "/"


def verify_release(repo: Path, trusted_root: Path, state: Path, version: str,
                   kinds: tuple[str, ...], fetcher_factory: Callable[[], FetcherInterface]
                   = LocalFetcher) -> dict[str, Image]:
    """The release's images, each verified and copied into state/targets.

    state/metadata keeps the client's trusted metadata between rollouts (so an
    older repository is refused); trusted_root is the pinned root. Raises
    ReleaseError, naming what failed, for anything that does not verify."""
    meta_dir = state / "metadata"
    target_dir = state / "targets" / version
    meta_dir.mkdir(parents=True, exist_ok=True)
    target_dir.mkdir(parents=True, exist_ok=True)
    try:
        updater = Updater(str(meta_dir), _file_url(repo / "metadata"), str(target_dir),
                          _file_url(repo / "targets"), fetcher=fetcher_factory(),
                          bootstrap=trusted_root.read_bytes())
        updater.refresh()
        images = {}
        for kind in kinds:
            info = updater.get_targetinfo(f"{kind}/{version}")
            if info is None:
                raise ReleaseError(f"the release has no {kind}/{version}")
            custom = info.custom or {}
            if custom.get("kind") != kind or custom.get("version") != version:
                raise ReleaseError(f"{kind}/{version} is labelled {custom}")
            dest = target_dir / kind
            if dest.exists():
                dest.unlink()  # always fetched and checked anew
            path = Path(updater.download_target(info, str(dest)))
            data = path.read_bytes()
            images[kind] = Image(kind, version, path, hashlib.sha256(data).hexdigest(), len(data))
            if images[kind].sha256 != info.hashes.get("sha256"):  # download_target checked it
                raise ReleaseError(f"{kind}/{version}: SHA-256 differs from the metadata")
        return images
    except ReleaseError:
        raise
    except exceptions.ExpiredMetadataError as e:
        raise ReleaseError(f"expired metadata: {e}") from e
    except exceptions.UnsignedMetadataError as e:
        raise ReleaseError(f"metadata not signed by the trusted keys: {e}") from e
    except (exceptions.LengthOrHashMismatchError, exceptions.DownloadLengthMismatchError) as e:
        raise ReleaseError(f"an image does not match its metadata: {e}") from e
    except (exceptions.BadVersionNumberError, exceptions.EqualVersionNumberError) as e:
        raise ReleaseError(f"metadata version problem (rollback?): {e}") from e
    except exceptions.RepositoryError as e:
        raise ReleaseError(f"the repository did not verify: {e}") from e
    except exceptions.DownloadError as e:
        raise ReleaseError(f"could not read the repository: {e}") from e
    except OSError as e:
        raise ReleaseError(f"could not read the repository: {e}") from e
