"""Location of the qualified S3 images consumed by all local writers."""

from pathlib import Path


def firmware_build_directory(project_root: Path) -> Path:
    return project_root / ".cache" / "firmware" / "s3"
