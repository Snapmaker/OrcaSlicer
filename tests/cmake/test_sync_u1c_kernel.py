import os
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path


SCRIPT = Path(__file__).resolve().parents[2] / "cmake" / "SyncU1CKernel.cmake"
SUBMODULE = "src/projectcore/3mf_engine"


@unittest.skipUnless(shutil.which("git") and shutil.which("cmake"), "Git and CMake required")
class SyncU1CKernelTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="u1c sync test ")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.env = os.environ.copy()
        self.env.update({
            "GIT_CONFIG_NOSYSTEM": "1",
            "GIT_CONFIG_GLOBAL": os.devnull,
            "GIT_ALLOW_PROTOCOL": "file",
            "GIT_TERMINAL_PROMPT": "0",
            "TEMP": str(self.root),
            "TMPDIR": str(self.root),
        })
        self.kernel = self.root / "kernel remote"
        self.host = self.root / "host checkout"
        for repo in (self.kernel, self.host):
            repo.mkdir()
            self.git(repo, "init", "-b", "main")
            self.git(repo, "config", "user.name", "U1C Test")
            self.git(repo, "config", "user.email", "u1c-test@example.invalid")
            self.git(repo, "config", "commit.gpgsign", "false")

        self.kernel_cmake = self.kernel / "CMakeLists.txt"
        self.kernel_cmake.write_text('message(FATAL_ERROR "Fixture must never be configured")\n', encoding="utf-8")
        self.git(self.kernel, "add", "CMakeLists.txt")
        self.git(self.kernel, "commit", "-m", "Initial kernel")
        self.pinned = self.git(self.kernel, "rev-parse", "HEAD")
        with self.kernel_cmake.open("a", encoding="utf-8") as stream:
            stream.write("# Newer remote revision\n")
        self.git(self.kernel, "commit", "-am", "Advance kernel branch")
        self.latest = self.git(self.kernel, "rev-parse", "HEAD")

        script_dir = self.host / "cmake"
        script_dir.mkdir()
        shutil.copyfile(SCRIPT, script_dir / SCRIPT.name)
        self.git(self.host, "config", "-f", ".gitmodules", "submodule.u1c.path", SUBMODULE)
        self.git(self.host, "config", "-f", ".gitmodules", "submodule.u1c.url", self.kernel.as_posix())
        self.git(self.host, "config", "-f", ".gitmodules", "submodule.u1c.branch", "main")
        self.git(self.host, "add", ".gitmodules", "cmake")
        self.pin(self.pinned)
        self.git(self.host, "commit", "-m", "Pin kernel")
        self.checkout = self.host / SUBMODULE

    def git(self, repo, *args):
        result = subprocess.run(
            ["git", "-C", str(repo), *args], env=self.env,
            capture_output=True, text=True, timeout=30,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result.stdout.strip()

    def pin(self, revision):
        self.git(self.host, "update-index", "--add", "--cacheinfo", "160000", revision, SUBMODULE)

    def sync(self, success=True):
        result = subprocess.run(
            ["cmake", "-P", str(self.host / "cmake" / SCRIPT.name)],
            env=self.env, capture_output=True, text=True, timeout=60,
        )
        output = result.stdout + result.stderr
        if success:
            self.assertEqual(result.returncode, 0, output)
        else:
            self.assertNotEqual(result.returncode, 0, output)
        return output

    def test_missing_checkout_uses_pinned_revision_not_branch_tip(self):
        self.assertFalse(self.checkout.exists())
        output = self.sync()
        self.assertEqual(self.git(self.checkout, "rev-parse", "HEAD"), self.pinned)
        self.assertIn("U1C kernel: submodule revision " + self.pinned, output)

    def test_changed_gitlink_updates_existing_checkout(self):
        self.sync()
        self.pin(self.latest)
        self.sync()
        self.assertEqual(self.git(self.checkout, "rev-parse", "HEAD"), self.latest)

    def test_repeat_preserves_local_changes_at_pinned_revision(self):
        self.sync()
        local_file = self.checkout / "CMakeLists.txt"
        local_file.write_text("# Local changes\n", encoding="utf-8")
        self.sync()
        self.assertEqual(local_file.read_text(encoding="utf-8"), "# Local changes\n")

    def test_conflicting_local_changes_fail_without_overwrite(self):
        self.sync()
        local_file = self.checkout / "CMakeLists.txt"
        local_file.write_text("# Local changes\n", encoding="utf-8")
        self.pin(self.latest)
        self.assertIn("U1C update failed", self.sync(success=False))
        self.assertEqual(local_file.read_text(encoding="utf-8"), "# Local changes\n")
        self.assertEqual(self.git(self.checkout, "rev-parse", "HEAD"), self.pinned)

    def test_missing_remote_reports_git_failure(self):
        self.git(self.host, "config", "-f", ".gitmodules", "submodule.u1c.url", (self.root / "missing remote").as_posix())
        output = self.sync(success=False)
        self.assertIn("U1C update failed", output)
        self.assertIn("missing remote", output)

    def test_missing_cmake_file_is_rejected(self):
        self.kernel_cmake.unlink()
        self.git(self.kernel, "commit", "-am", "Remove kernel entry")
        self.pin(self.git(self.kernel, "rev-parse", "HEAD"))
        output = " ".join(self.sync(success=False).split())
        self.assertIn("after U1C submodule initialization", output)


if __name__ == "__main__":
    unittest.main()
