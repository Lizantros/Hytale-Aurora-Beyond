from pathlib import Path
import sys
import re
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import linux_hook
from prepare_shaders import classify


class LinuxInstallTests(unittest.TestCase):
    def test_settings_merge_preserves_new_options_and_disables_windows_features(self):
        defaults = "#define AU_SCREEN_BRIGHTNESS 1.0\n#define AU_LIGHT_CACHE_SECONDS 1.0\n#define AU_DLSS 0\n#define AU_GI_DENOISER 1\n"
        previous = "#define AU_SCREEN_BRIGHTNESS 1.4\n#define AU_DLSS 1\n#define AU_GI_DENOISER 2\n"
        merged = linux_hook.merge_settings(defaults, previous)
        self.assertIn("AU_SCREEN_BRIGHTNESS 1.4", merged)
        self.assertIn("AU_LIGHT_CACHE_SECONDS 1.0", merged)
        self.assertIn("AU_DLSS 0", merged)
        self.assertIn("AU_GI_DENOISER 1", merged)

    def test_dlss_build_preserves_dlss_and_frame_generation_settings(self):
        defaults = "#define AU_DLSS 0\n#define AU_GI_DENOISER 1\n#define AU_RENDER_SCALE 100\n#define AU_DLSS_FRAMEGEN 0\n"
        previous = "#define AU_DLSS 1\n#define AU_GI_DENOISER 2\n#define AU_RENDER_SCALE 77\n#define AU_DLSS_FRAMEGEN 2\n"
        merged = linux_hook.merge_settings(defaults, previous, dlss_supported=True)
        self.assertIn("AU_DLSS 1", merged)
        self.assertIn("AU_GI_DENOISER 2", merged)
        self.assertIn("AU_RENDER_SCALE 77", merged)
        self.assertIn("AU_DLSS_FRAMEGEN 2", merged)
        merged_no_dlss = linux_hook.merge_settings(defaults, previous, dlss_supported=False)
        self.assertIn("AU_DLSS_FRAMEGEN 0", merged_no_dlss)

    def test_optimized_upgrade_keeps_framegen_independent_of_upscaling(self):
        defaults = (Path(__file__).resolve().parents[2] / "shaderpack/include/AU_Settings.glsl").read_text()
        for mode in (0, 1, 2, 3, 5):
            for dlss in (0, 1):
                previous = f"#define AU_DLSS_FRAMEGEN {mode}\n#define AU_DLSS {dlss}\n#define AU_FAST_LIGHTS 0\n"
                merged = linux_hook.merge_settings(defaults, previous, True, optimized=True)
                for name, value in (("DLSS_FRAMEGEN", mode), ("DLSS", dlss), ("FAST_LIGHTS", 1), ("FAST_SAMPLING", 1)):
                    self.assertRegex(merged, rf"(?m)^#define AU_{name} {value}\b")
                self.assertEqual(linux_hook.merge_settings(defaults, merged, True), merged)

    def test_horizons_upgrade_is_opt_in_and_keeps_the_mode(self):
        defaults = (Path(__file__).resolve().parents[2] / "shaderpack/include/AU_Settings.glsl").read_text()
        old = "#define AU_DLSS_FRAMEGEN 2\n#define AU_DLSS 1\n"
        self.assertIn("#define AU_HORIZONS 0", linux_hook.merge_settings(defaults, old, True))
        for previous, expected in (("", 2), ("#define AU_HORIZONS 1\n", 1), ("#define AU_HORIZONS 4\n", 2)):
            merged = linux_hook.merge_settings(defaults, old + previous, True, optimized=True, horizons=True)
            for name, value in (("HORIZONS", expected), ("DISTANCE_SHADING", 1), ("DLSS_FRAMEGEN", 2),
                                ("DLSS", 1), ("FAST_LIGHTS", 1), ("FAST_SAMPLING", 1)):
                self.assertRegex(merged, rf"(?m)^#define AU_{name} {value}\b")

    def test_legacy_zeroed_dlss_settings_are_migrated(self):
        defaults = (Path(__file__).resolve().parents[2] / "shaderpack/include/AU_Settings.glsl").read_text()
        legacy = re.sub(r"(?m)^(#define\s+AU_DLSS\w*\s+)[-+]?\d+(?:\.\d+)?", r"\g<1>0", defaults)
        merged = linux_hook.merge_settings(defaults, legacy, dlss_supported=True)
        for name in ("AU_DLSS_JITTER", "AU_DLSS_JITTER_SX", "AU_DLSS_JITTER_SY",
                     "AU_DLSS_MOTION_SX", "AU_DLSS_MOTION_SY"):
            self.assertRegex(merged, rf"(?m)^#define {name} 1\b")
        self.assertRegex(merged, r"(?m)^#define AU_DLSS_SHARPNESS 0.2\b")
        self.assertRegex(merged, r"(?m)^#define AU_DLSS 0\b")
        self.assertEqual(linux_hook.merge_settings(defaults, merged, True), merged)

    def test_unsupported_then_supported_preserves_dlss_tuning(self):
        defaults = "#define AU_DLSS 0\n#define AU_DLSS_JITTER 1\n#define AU_DLSS_JITTER_SX 1\n#define AU_DLSS_JITTER_SY 1\n#define AU_DLSS_MOTION_SX 1\n#define AU_DLSS_MOTION_SY 1\n#define AU_DLSS_SHARPNESS 0.2\n"
        custom = defaults.replace("AU_DLSS 0", "AU_DLSS 1").replace("AU_DLSS_JITTER 1", "AU_DLSS_JITTER 0").replace("AU_DLSS_MOTION_SX 1", "AU_DLSS_MOTION_SX -1").replace("AU_DLSS_SHARPNESS 0.2", "AU_DLSS_SHARPNESS 0.4")
        disabled = linux_hook.merge_settings(defaults, custom, False)
        upgraded = linux_hook.merge_settings(defaults, disabled, True)
        self.assertEqual(upgraded, custom.replace("AU_DLSS 1", "AU_DLSS 0"))

    def test_ice_material_has_transmission_tag(self):
        self.assertEqual(classify("Ice_Blue"), (1, 6))
        self.assertEqual(classify("Glass_Clear"), (1, 7))
        self.assertEqual(classify("Wood_Oak_Planks"), (0, 0))

    def test_curated_material_rules(self):
        # tools/material_rules.txt, shared with the Windows installer.
        expected = {
            "Clay_Smooth_Red": (0, 0), "Rock_Chalk_Brick_Smooth": (0, 0), "Soil_Hive_Brick_Smooth": (0, 0),
            "Rock_Marble_Cobble": (3, 4), "Rock_Marble_Brick_Top": (1, 4), "WhiteTiles": (1, 5),
            "Rock_Sandstone_Brick_Smooth": (1, 2), "Rock_Stone_Brick_Smooth": (1, 3),
            "Metal_Iron_Smooth": (2, 6), "Metal_Goblin_Iron": (2, 2), "Rock_Gold_Brick": (2, 4),
            "Soil_Grass_GS": (3, 7), "Soil_grass_Side_Mask_GS": (0, 0), "Plant_Grass_Lush": (0, 0),
            "Rock_Stone_Mossy": (3, 5), "Cloth_Red": (3, 5), "Rock_Stone": (3, 3), "Rock_Ice": (1, 6),
            "Transition_Soil_Grass_GS": (0, 0), "Wood_Birch_Trunk": (0, 0),
        }
        for name, material in expected.items():
            self.assertEqual(classify(name), material, name)

    @patch.object(linux_hook, "require_stopped")
    def test_install_update_uninstall_and_game_update(self, stopped):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            client = root / "Client"
            client.mkdir()
            original = b"\x7fELF\x02\x01" + b"\0" * 12 + b"\x3e\x00" + b"original SDL library"
            library = client / "libSDL3.so"
            library.write_bytes(original)
            proxy = root / "proxy.so"
            proxy.write_bytes(original + linux_hook.MARKER)
            pack = root / "pack"
            (pack / "include").mkdir(parents=True)
            defaults = "#define AU_SCREEN_BRIGHTNESS 1.0\n#define AU_LIGHT_CACHE_SECONDS 1.0\n#define AU_DLSS 0\n"
            (pack / "include/AU_Settings.glsl").write_text(defaults)
            installed = linux_hook.install(client, proxy, pack)
            self.assertTrue(linux_hook.installed(client))
            self.assertEqual((client / linux_hook.BACKUP).read_bytes(), original)
            settings = installed / "include/AU_Settings.glsl"
            settings.write_text("#define AU_SCREEN_BRIGHTNESS 1.5\n#define AU_DLSS 1\n")
            presets = installed / "presets"
            presets.mkdir()
            custom = "// Aurora preset: Cave\n#define AU_SCREEN_BRIGHTNESS 1.5\n"
            (presets / "preset-00.glsl").write_text(custom)
            masks = installed / "sss/Blocks/Foliage/Leaves"
            masks.mkdir(parents=True)
            (masks / "Oak.png").write_bytes(b"custom mask fixture")
            linux_hook.install(client, proxy, pack)
            self.assertIn("AU_SCREEN_BRIGHTNESS 1.5", settings.read_text())
            self.assertIn("AU_LIGHT_CACHE_SECONDS 1.0", settings.read_text())
            self.assertIn("AU_DLSS 0", settings.read_text())
            self.assertEqual((presets / "preset-00.glsl").read_text(), custom)
            self.assertEqual((masks / "Oak.png").read_bytes(), b"custom mask fixture")
            proxy.write_bytes(original + linux_hook.MARKER + linux_hook.DLSS_MARKER)
            settings.write_text("#define AU_SCREEN_BRIGHTNESS 1.5\n#define AU_DLSS 1\n")
            linux_hook.install(client, proxy, pack)
            self.assertIn("AU_DLSS 1", settings.read_text())
            linux_hook.uninstall(client)
            self.assertEqual(library.read_bytes(), original)
            self.assertTrue(settings.is_file())
            linux_hook.install(client, proxy, pack)
            updated = original + b"newer game version"
            library.write_bytes(updated)
            linux_hook.uninstall(client)
            self.assertEqual(library.read_bytes(), updated)


if __name__ == "__main__":
    unittest.main()
