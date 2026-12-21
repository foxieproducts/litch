#!/usr/bin/env python3
"""Admit and publish exact firmware assets with public HTTPS readback."""

from __future__ import annotations

import hashlib
import json
from pathlib import Path
import re
import tempfile
import time
from urllib import error, request

import official_candidate as candidate
from firmware_provenance import MAX_RECORD_BYTES, admit_server_image, recognition


IO_TIMEOUT = 15
TRANSFER_TIMEOUT = 60
MAX_CATALOG_BYTES = 32768
CATALOG_READBACK_DELAYS_SECONDS = (0, 1, 2, 4, 8)


class PublicationError(ValueError):
    pass


class NoRedirect(request.HTTPRedirectHandler):
    def redirect_request(self, *args, **kwargs):
        return None


def publication_binding(source_sha: str, receipt_sha: str, build_sha: str,
                        channel: str, previous_sha: str, other_sha: str) -> str:
    """Bind a reviewed publication to its exact candidate and both live catalogs."""
    if not isinstance(source_sha, str) or not candidate.SOURCE_PATTERN.fullmatch(source_sha):
        raise PublicationError("publication binding source must be a full lowercase commit SHA")
    for name, digest in (("final receipt", receipt_sha), ("build receipt", build_sha)):
        if not isinstance(digest, str) or not candidate.artifact.SHA256_PATTERN.fullmatch(digest):
            raise PublicationError(f"publication binding {name} must be a lowercase SHA-256")
    if channel not in ("beta", "stable"):
        raise PublicationError("publication binding channel is invalid")
    for name, digest in (("previous catalog", previous_sha), ("other catalog", other_sha)):
        if (not isinstance(digest, str)
                or (digest != "missing" and not candidate.artifact.SHA256_PATTERN.fullmatch(digest))):
            raise PublicationError(f"publication binding {name} must be its SHA-256 or 'missing'")
    payload = json.dumps({
        "schema_version": 1,
        "source_sha": source_sha,
        "receipt_sha": receipt_sha,
        "build_sha": build_sha,
        "channel": channel,
        "previous_sha": previous_sha,
        "other_sha": other_sha,
    }, sort_keys=True, separators=(",", ":")).encode("ascii")
    return hashlib.sha256(payload).hexdigest()


def public_read(name: str, maximum: int, missing_ok: bool = False) -> bytes | None:
    """Read exactly the unauthenticated, nonredirected origin used by the app."""
    opener = request.build_opener(NoRedirect())
    started = time.monotonic()
    req = request.Request(f"{candidate.PUBLIC_BASE_URL}/{name}", headers={
        "Cache-Control": "no-cache", "Accept-Encoding": "identity",
        "User-Agent": "Litch-release-verifier/1",
    })
    try:
        with opener.open(req, timeout=IO_TIMEOUT) as response:
            if response.status != 200:
                raise PublicationError("public readback requires HTTP 200")
            if response.headers.get("Content-Encoding", "identity") != "identity":
                raise PublicationError("public readback used unexpected content encoding")
            data = bytearray()
            while True:
                if time.monotonic() - started > TRANSFER_TIMEOUT:
                    raise PublicationError("public readback exceeded its deadline")
                block = response.read1(min(65536, maximum + 1 - len(data)))
                if not block:
                    return bytes(data)
                data.extend(block)
                if len(data) > maximum:
                    raise PublicationError("public readback exceeded its size limit")
    except error.HTTPError as exc:
        if exc.code == 404 and missing_ok:
            return None
        raise PublicationError(f"public readback failed (HTTP {exc.code}); redirects are refused") from None
    except (OSError, error.URLError) as exc:
        raise PublicationError("public HTTPS readback failed; catalog delivery is unverified") from None




def check_previous(previous: bytes | None, expected: str) -> None:
    actual = "missing" if previous is None else candidate.sha256(previous)
    if actual != expected:
        raise PublicationError("live catalog changed since approval; inspect and approve its exact digest")


def _bound_catalog(data: bytes, channel: str) -> dict:
    """Validate catalog identity and immutable asset metadata before binding it."""
    try:
        catalog = json.loads(data)
        if not isinstance(catalog, dict):
            raise ValueError
        version = catalog["version"]
        artifact = catalog["artifact"]
        notes = catalog["notes"]
        if (type(catalog.get("schema_version")) is not int or catalog["schema_version"] != 1
                or catalog.get("channel") != channel
                or catalog.get("target") != "esp32s3"
                or type(catalog.get("chip_id")) is not int
                or catalog["chip_id"] != candidate.artifact.ESP32S3_CHIP_ID
                or not isinstance(version, str)
                or not candidate.release_identity.VERSION.fullmatch(version)
                or not isinstance(artifact, dict) or not isinstance(notes, dict)):
            raise ValueError
        candidate.release_identity.sequence(version)
        artifact_sha = artifact["sha256"]
        image_sha = artifact["image_sha256"]
        notes_sha = notes["sha256"]
        if (not candidate.artifact.SHA256_PATTERN.fullmatch(artifact_sha)
                or not candidate.artifact.SHA256_PATTERN.fullmatch(image_sha)
                or not candidate.artifact.SHA256_PATTERN.fullmatch(notes_sha)
                or type(artifact["size_bytes"]) is not int
                or not 0 < artifact["size_bytes"] <= candidate.artifact.MAX_OFFICIAL_ESP32S3_FIRMWARE_SIZE
                or type(notes["size_bytes"]) is not int
                or not 0 < notes["size_bytes"] <= candidate.artifact.MAX_NOTES_SIZE):
            raise ValueError
        names = candidate.artifact.release_names(channel, version, artifact_sha, notes_sha)
        if (artifact["url"] != f"{candidate.PUBLIC_BASE_URL}/{names['firmware_immutable']}"
                or notes["url"] != f"{candidate.PUBLIC_BASE_URL}/{names['notes_immutable']}"):
            raise ValueError
        return catalog
    except (KeyError, TypeError, ValueError):
        raise PublicationError(f"the live {channel} catalog identity or artifact metadata is invalid") from None


def register_provenance(host, manifest: dict, read) -> None:
    """Called under the publication lock, only after exact release admission."""
    digest = admit_server_image(manifest, read)
    name, record = recognition(digest)
    # Restricted S3 origins can hide a missing key behind HTTP 403. Absence
    # is not inferred: the conditional create cannot replace an existing key,
    # and only exact public readback establishes registration.
    host.create(name, record)
    if read(name, MAX_RECORD_BYTES) != record:
        raise PublicationError("official image recognition readback mismatch")


def has_provenance(manifest: dict, read) -> bool:
    name, record = recognition(manifest["artifact"]["image_sha256"])
    try:
        return read(name, MAX_RECORD_BYTES, True) == record
    except PublicationError:
        return False  # The writer still must conditionally create and read back.


def publish(directory: Path, source_sha: str, receipt_sha: str, previous_sha: str,
            connect, read=public_read, *, binding: str | None = None) -> None:
    """Keep the old catalog until verified public assets are all available."""
    receipt = candidate.verify(directory, source_sha, receipt_sha)
    compliance = candidate.require_compliance(receipt)
    if receipt["notes_status"] != "reviewed":
        raise PublicationError("release notes are still a draft; review and finalize them before publication")
    if previous_sha != "missing" and not candidate.artifact.SHA256_PATTERN.fullmatch(previous_sha):
        raise PublicationError("previous catalog must be its approved SHA-256 or 'missing'")
    if (binding is not None
            and not candidate.artifact.SHA256_PATTERN.fullmatch(binding)):
        raise PublicationError("publication binding must be a lowercase SHA-256")
    payloads = {path: (directory / path).read_bytes() for path in receipt["files"]}
    if any(candidate.sha256(data) != receipt["files"][path] for path, data in payloads.items()):
        raise PublicationError("candidate changed after admission")
    manifest_path = next(path for path in payloads if path.startswith("catalog/"))
    name = Path(manifest_path).name
    manifest_bytes = payloads[manifest_path]
    manifest = json.loads(manifest_bytes)
    previous = read(name, MAX_CATALOG_BYTES, True)
    if previous == manifest_bytes:
        # Safe retry after a lost final response: success requires all assets too.
        for path, data in payloads.items():
            if path.startswith("assets/") and read(Path(path).name, len(data)) != data:
                raise PublicationError("published candidate asset readback mismatch")
        if not has_provenance(manifest, read):
            host = connect()
            locked = False
            try:
                host.lock()
                locked = True
                check_previous(read(name, MAX_CATALOG_BYTES), candidate.sha256(manifest_bytes))
                register_provenance(host, manifest, read)
            finally:
                try:
                    if locked:
                        host.unlock()
                finally:
                    host.close()
        return
    check_previous(previous, previous_sha)
    same_version_repeat = False
    if previous is not None:
        old = json.loads(previous)
        if candidate.release_identity.VERSION.fullmatch(old.get("version", "")):
            def order(version):
                series = candidate.release_identity.release_series(version)
                return (*map(int, series.split(".")), candidate.release_identity.sequence(version))
            if order(old["version"]) > order(receipt["version"]):
                raise PublicationError("A newer app catalog exists; refusing rollback")
        same_version_repeat = (
            candidate.release_identity.canonical_version(old.get("version"))
            == candidate.release_identity.canonical_version(receipt["version"]))
        if same_version_repeat and binding is None:
            raise PublicationError("same-version publication requires a verified publication binding")
    else:
        # First-manifest migration must not reuse a legacy version for new bytes:
        # old boards can verify only the version after reboot.
        suffix = "_beta" if receipt["channel"] == "beta" else ""
        old_notes = read(f"version{suffix}.md", candidate.artifact.MAX_NOTES_SIZE, True)
        if old_notes is not None:
            versions = re.findall(rb"(?m)^Version: ([^\r\n]+)$", old_notes)
            if len(versions) != 1:
                raise PublicationError("legacy version is ambiguous; resolve migration before publication")
            if (candidate.release_identity.canonical_version(versions[0].decode("utf-8"))
                    == candidate.release_identity.canonical_version(receipt["version"])):
                old_binary = read(
                    f"firmware{suffix}.bin",
                    candidate.artifact.MAX_OFFICIAL_ESP32S3_FIRMWARE_SIZE,
                )
                if candidate.sha256(old_binary) != manifest["artifact"]["sha256"]:
                    raise PublicationError("legacy version already names different firmware; commit a new version")

    host = connect()  # All local and prior-state checks precede any storage mutation.
    locked = False
    try:
        host.lock()
        locked = True
        locked_previous = read(name, MAX_CATALOG_BYTES, True)
        check_previous(locked_previous, previous_sha)
        # Both channels share this lock. During migration a deployed version
        # may have no release record in this repository.
        other = "manifest.json" if receipt["channel"] == "beta" else "manifest_beta.json"
        other_bytes = read(other, MAX_CATALOG_BYTES)
        other_catalog = json.loads(other_bytes)
        if binding is not None:
            if locked_previous is not None:
                _bound_catalog(locked_previous, receipt["channel"])
            other_catalog = _bound_catalog(other_bytes, "stable" if receipt["channel"] == "beta" else "beta")
            expected_binding = publication_binding(
                source_sha, receipt_sha, receipt.get("build_receipt_sha256"), receipt["channel"],
                "missing" if locked_previous is None else candidate.sha256(locked_previous),
                candidate.sha256(other_bytes),
            )
            if binding != expected_binding:
                raise PublicationError("publication binding does not match the candidate and locked live catalogs")
        other_same_version = (
            candidate.release_identity.canonical_version(other_catalog["version"])
            == candidate.release_identity.canonical_version(receipt["version"])
        )
        same_firmware = (
            other_catalog.get("artifact", {}).get("sha256") == manifest["artifact"]["sha256"]
            and other_catalog.get("artifact", {}).get("image_sha256") == manifest["artifact"]["image_sha256"]
        )
        if receipt["channel"] == "stable" and binding is not None:
            if not other_same_version or not same_firmware:
                raise PublicationError(
                    "stable publication requires the active same-version Beta with matching firmware and image bytes")
        if other_same_version and not same_firmware:
            if not (receipt["channel"] == "beta" and same_version_repeat):
                raise PublicationError("This version names different firmware in the other channel")
        with tempfile.TemporaryDirectory(prefix="litch-firmware-publication-") as temporary:
            readback_dir = Path(temporary) / "readback"
            readback_dir.mkdir()
            immutable_names = {Path(manifest[key]["url"]).name for key in ("artifact", "notes")}
            immutable_names.add(compliance["filename"])
            if candidate.separate_source_notice(receipt):
                immutable_names.add(candidate.source_notice_name(compliance))
            assets = [path for path in payloads if path.startswith("assets/")]
            assets.sort(key=lambda path: (Path(path).name not in immutable_names, path))
            for path in assets:
                asset_name, data = Path(path).name, payloads[path]
                immutable = asset_name in immutable_names
                created = host.create(asset_name, data) if immutable else False
                if not immutable:
                    host.replace(asset_name, data)
                delivered = read(asset_name, len(data))
                if delivered != data:
                    if immutable and not created:
                        raise PublicationError("immutable asset already exists with different bytes")
                    raise PublicationError("public asset readback mismatch; catalog withheld")
                (readback_dir / asset_name).write_bytes(delivered)
            candidate.stage_catalog(directory, source_sha, receipt_sha,
                                    readback_dir, Path(temporary) / "catalog")
            check_previous(read(name, MAX_CATALOG_BYTES, True), previous_sha)
            host.replace(name, manifest_bytes)
            # The public endpoint can briefly lag behind the acknowledged PUT.
            # Poll only while it still serves the exact approved prior state.
            for delay in CATALOG_READBACK_DELAYS_SECONDS:
                if delay:
                    time.sleep(delay)
                delivered = read(name, MAX_CATALOG_BYTES, previous is None)
                if delivered == manifest_bytes:
                    register_provenance(host, manifest, read)
                    return
                if delivered != previous:
                    break
            raise PublicationError("catalog readback mismatch; publication may have occurred, inspect before retry")
    finally:
        try:
            if locked:
                host.unlock()
        finally:
            host.close()
