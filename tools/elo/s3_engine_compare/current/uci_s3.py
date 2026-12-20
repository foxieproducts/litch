#!/usr/bin/env python3
"""Compatible current-profile entry point for the shared S3 UCI session."""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[4]))
from tools.elo.s3_engine_compare import uci_session


def main(argv=None):
    uci_session.main(uci_session.CurrentProfile(), argv)


if __name__ == '__main__':
    main()
