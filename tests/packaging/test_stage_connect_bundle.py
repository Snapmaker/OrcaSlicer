import importlib.util
import tempfile
import unittest
from pathlib import Path


SCRIPT_PATH = Path(__file__).parents[2] / "scripts" / "packaging" / "stage_connect_bundle.py"
SPEC = importlib.util.spec_from_file_location("stage_connect_bundle", SCRIPT_PATH)
assert SPEC is not None and SPEC.loader is not None
stage_connect_bundle = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(stage_connect_bundle)


class StageConnectBundleTest(unittest.TestCase):
    def test_asset_mappings_match_staging_targets(self) -> None:
        targets = stage_connect_bundle.STAGE_PLATFORMS
        self.assertEqual(targets["macos-universal"], ("macos-universal",))
        self.assertEqual(set(stage_connect_bundle.ASSET_KEYS), {key for keys in targets.values() for key in keys})

    def test_macos_universal_release_url(self) -> None:
        filename = stage_connect_bundle.asset_filename("v1.11.4", "macos-universal")
        self.assertEqual(
            stage_connect_bundle.download_url("v1.11.4", filename),
            "https://github.com/Snapmaker/snapmaker_control/releases/download/v1.11.4/"
            "snapmaker_control-1.11.4-macos-universal-app.zip",
        )

    def test_macos_staging_removes_legacy_binaries_but_keeps_the_helper(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            resources = Path(temporary)
            helper = resources / "SnapmakerControl.app"
            helper.mkdir()
            legacy = [resources / f"snapmaker_control_macos_{arch}" for arch in ("x64", "arm64")]
            for binary in legacy:
                binary.touch()

            stage_connect_bundle.remove_stale_cli_files(resources, ("macos-universal",))

            self.assertTrue(helper.is_dir())
            for binary in legacy:
                self.assertFalse(binary.exists())

    def test_identical_web_fingerprints(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            first = Path(temporary) / "first"
            second = Path(temporary) / "second"
            for root in (first, second):
                (root / "assets").mkdir(parents=True)
                (root / "index.html").write_text("index", encoding="utf-8")
                (root / "assets" / "main.js").write_bytes(b"main")

            self.assertEqual(
                stage_connect_bundle.web_fingerprint(first),
                stage_connect_bundle.web_fingerprint(second),
            )

    def test_changed_web_content_has_different_fingerprint(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            first = Path(temporary) / "first"
            second = Path(temporary) / "second"
            for root in (first, second):
                root.mkdir()
                (root / "index.html").write_text("index", encoding="utf-8")
            (second / "index.html").write_text("changed", encoding="utf-8")

            self.assertNotEqual(
                stage_connect_bundle.web_fingerprint(first),
                stage_connect_bundle.web_fingerprint(second),
            )

    def test_missing_web_directory_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as temporary:
            with self.assertRaises(RuntimeError):
                stage_connect_bundle.web_fingerprint(Path(temporary) / "missing")


if __name__ == "__main__":
    unittest.main()
