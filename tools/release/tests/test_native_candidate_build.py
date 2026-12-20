"""Exercise the public release launcher with local fixture commits and a recording Docker CLI."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import textwrap
import unittest


ROOT = Path(__file__).resolve().parents[3]
LAUNCHER = Path("tools/release/build_native_candidate.sh")
IMAGE = Path("tools/idf6/container-image.txt")


class NativeCandidateLauncherTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory()
        self.addCleanup(self.temporary.cleanup)
        self.base = Path(self.temporary.name)
        self.repo = self.base / "project"
        self.repo.mkdir()
        self.git(self.repo, "init", "-q")
        engine = self.base / "engine"
        engine.mkdir()
        self.git(engine, "init", "-q")
        (engine / "engine.cpp").write_text("// fixture\n")
        self.git(engine, "add", ".")
        self.git(engine, "commit", "-qm", "engine")
        self.engine_sha = self.git(engine, "rev-parse", "HEAD")
        self.git(self.repo, "-c", "protocol.file.allow=always", "submodule", "add", "-q", str(engine), "lib/litch-max")
        for item in (LAUNCHER, IMAGE):
            (self.repo / item).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(ROOT / item, self.repo / item)
        self.git(self.repo, "add", ".")
        self.git(self.repo, "commit", "-qm", "product")
        self.source_sha = self.git(self.repo, "rev-parse", "HEAD")
        self.output = self.base / "release"
        self.record = self.base / "docker.json"
        docker = self.base / "docker"
        docker.write_text(textwrap.dedent("""\
            #!/usr/bin/env python3
            import json, os, subprocess, sys
            from pathlib import Path
            args = sys.argv[1:]
            mounts = [dict(part.split("=", 1) for part in value.split(",") if "=" in part)
                      for value in args if value.startswith("type=bind,")]
            paths = {m["target"]: Path(m["source"]) for m in mounts}
            def head(path):
                return subprocess.check_output(["git", "-C", str(path), "rev-parse", "HEAD"], text=True).strip()
            Path(os.environ["RECORD"]).write_text(json.dumps({
                "args": args, "source": head(paths["/project"]), "engine": head(paths["/project"] / "lib/litch-max")}))
            (paths["/output"] / "firmware.bin").write_bytes(b"firmware fixture")
            if os.environ.get("FAIL_DOCKER"):
                sys.exit(3)
            (paths["/output"] / ("firmware_compliance_" + "a"*64 + ".tar.gz")).write_bytes(b"bundle fixture")
        """))
        docker.chmod(0o755)
        self.env = dict(os.environ, PATH=f"{self.base}{os.pathsep}{os.environ['PATH']}",
                        RECORD=str(self.record), LITCH_RELEASE_BUILD_ENV="docker")

    @staticmethod
    def git(repo, *args):
        return subprocess.check_output(["git", "-c", "user.name=Fixture", "-c", "user.email=fixture@example.invalid",
                                        "-c", "commit.gpgsign=false", "-c", "core.hooksPath=/dev/null",
                                        "-C", str(repo), *args], text=True).strip()

    def launch(self, sha=None):
        return subprocess.run([str(self.repo / LAUNCHER), "--source-sha", sha or self.source_sha,
                               "--output", str(self.output)], env=self.env, capture_output=True, text=True)

    def test_pinned_container_receives_exact_clean_project_and_engine(self):
        result = self.launch()
        self.assertEqual(result.returncode, 0, result.stderr)
        ran = json.loads(self.record.read_text())
        self.assertEqual((ran["source"], ran["engine"]), (self.source_sha, self.engine_sha))
        image = (ROOT / IMAGE).read_text().strip()
        self.assertIn(image, ran["args"])
        self.assertIn("LITCH_RELEASE_DOCKER_IMAGE=" + image, ran["args"])
        self.assertIn("linux/amd64", ran["args"])
        self.assertTrue(any(a.endswith("target=/project,readonly") for a in ran["args"]))
        self.assertEqual(ran["args"][-6:], ["_build", self.source_sha, "/tmp/litch-build",
                                            "/tmp/litch-downloads", "/output", "online"])
        self.assertEqual(len(list(self.output.iterdir())), 2)
        self.assertNotEqual(self.launch().returncode, 0)

    def test_activated_toolchain_cannot_inherit_a_container_claim(self):
        python = self.base / "python"
        python.write_text(textwrap.dedent("""\
            #!/usr/bin/env python3
            import json, os, sys
            from pathlib import Path
            Path(os.environ["RECORD"]).write_text(json.dumps({
                "command": sys.argv[1], "container": os.environ.get("LITCH_RELEASE_DOCKER_IMAGE")}))
            sys.exit(12)
            """))
        python.chmod(0o755)
        self.env.update(LITCH_RELEASE_BUILD_ENV="activated", LITCH_RELEASE_DOCKER_IMAGE="stale")
        result = self.launch()
        self.assertEqual(result.returncode, 12, result.stderr)
        self.assertEqual(json.loads(self.record.read_text()),
                         {"command": "tools/idf6/build.py", "container": ""})
        self.assertFalse(self.output.exists())

    def test_failure_or_unreviewed_checkout_never_publishes_partial_output(self):
        self.assertNotEqual(self.launch("0" * 40).returncode, 0)
        extra = self.repo / "uncommitted"
        extra.touch()
        self.assertNotEqual(self.launch().returncode, 0)
        extra.unlink()
        self.assertFalse(self.record.exists())
        self.env["FAIL_DOCKER"] = "1"
        self.assertNotEqual(self.launch().returncode, 0)
        self.assertTrue(self.record.exists())
        self.assertFalse(self.output.exists())
        self.assertFalse(list(self.base.glob(".litch-native-*")))


if __name__ == "__main__":
    unittest.main()
