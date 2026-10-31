#!/usr/bin/env python3
"""离线依赖分发生成器的精确图选择、源码预检和失败原子性合同。"""

import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

from test_offline_verify import REVISION, make_bundle, make_source_archive


ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts/build/dependencies.py"
SPEC = importlib.util.spec_from_file_location("dependencies", SCRIPT)
GENERATOR = importlib.util.module_from_spec(SPEC)
SPEC.loader.exec_module(GENERATOR)

FAKE_CONAN = '''import json, os, shutil, sys
from pathlib import Path

arguments = sys.argv[1:]
home = Path(os.environ["CONAN_HOME"])
with open(os.environ["BUNDLE_CALLS"], "a") as stream:
    stream.write(json.dumps({"arguments": arguments, "home": str(home)}) + "\\n")
if arguments == ["--version"]:
    print("Conan version " + os.environ.get("FAKE_CONAN_VERSION", "2.29.1"))
elif arguments[:2] == ["profile", "detect"]:
    path = Path(arguments[arguments.index("--name") + 1])
    path.write_text("[settings]\\nos=Linux\\narch=x86_64\\ncompiler=gcc\\ncompiler.version=13\\n"
                    "compiler.libcxx=libstdc++11\\ncompiler.cppstd=gnu17\\nbuild_type=Release\\n")
elif arguments[:2] == ["graph", "info"]:
    host = Path(arguments[arguments.index("-pr:h") + 1]).read_text()
    build = Path(arguments[arguments.index("-pr:b") + 1]).read_text()
    with open(os.environ["BUNDLE_PROFILES"], "w") as stream:
        json.dump({"host": host, "build": build}, stream)
    path = Path(arguments[arguments.index("--out-file") + 1])
    path.write_text(os.environ["FAKE_GRAPH"])
elif arguments[:2] == ["cache", "path"]:
    name = arguments[2].split("/", 1)[0]
    path = home / "p" / name / "s"
    if not path.is_dir():
        print("模拟 cache 中不存在 source", file=sys.stderr)
        raise SystemExit(7)
    print(path)
elif arguments[:2] == ["cache", "save"]:
    ref = arguments[2]
    if ref == os.environ.get("FAKE_SAVE_FAILURE"):
        print("模拟 cache save 失败", file=sys.stderr)
        raise SystemExit(8)
    name = ref.split("/", 1)[0]
    target = Path(arguments[arguments.index("--file") + 1])
    shutil.copy2(home / "archives" / (name + ".tgz"), target)
elif not arguments or arguments[0] != "export":
    print("未预期的 Conan 调用", file=sys.stderr)
    raise SystemExit(9)
'''


class PrepareOfflineBundleTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="prepare-offline-bundle-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.env_dir = make_bundle(self.root)
        self.conan_home = self.root / "prepared-conan-home"
        (self.conan_home / "p").mkdir(parents=True)
        (self.conan_home / "p/cache.sqlite3").touch()
        (self.conan_home / "archives").mkdir()
        self.record = self.root / "calls.jsonl"
        self.profiles = self.root / "profiles.json"
        self.binary_dir = self.root / "bin"
        self.binary_dir.mkdir()
        self.conan = self.write_tool("explicit-conan", FAKE_CONAN)
        self.write_tool("cmake", 'print("cmake version 3.29.7")\n')
        self.dependencies = ("alpha/1.0.0", "beta/2.0.0", "gamma/3.0.0", "tool/4.0.0")
        for dependency in self.dependencies:
            self.prepare_cache_dependency(dependency)
        nodes = {
            "0": {"ref": "sandbox/0.0.1", "recipe": "Consumer"},
            "1": {"ref": "alpha/1.0.0#" + REVISION, "recipe": "Cache", "context": "host"},
            "2": {"ref": "beta/2.0.0#" + REVISION, "recipe": "Cache", "context": "host"},
            "3": {"ref": "gamma/3.0.0#" + REVISION, "recipe": "Cache", "context": "host", "test": True},
            "4": {"ref": "tool/4.0.0#" + REVISION, "recipe": "Cache", "context": "build"},
            "5": {"ref": "cmake/3.29.7#platform", "recipe": "Platform", "context": "build"},
            "6": {"ref": "virtual/1.0", "recipe": "Virtual"},
        }
        self.graph = {"graph": {"nodes": nodes}}
        self.env = dict(os.environ, PATH=str(self.binary_dir), BUNDLE_CALLS=str(self.record),
                        BUNDLE_PROFILES=str(self.profiles), FAKE_GRAPH=json.dumps(self.graph))

    def write_tool(self, name, body):
        path = self.binary_dir / name
        path.write_text(f"#!{sys.executable}\n" + body, encoding="utf-8")
        path.chmod(0o755)
        return str(path)

    def prepare_cache_dependency(self, dependency, **arguments):
        name = dependency.split("/", 1)[0]
        source = self.conan_home / "p" / name / "s/src/library.cpp"
        source.parent.mkdir(parents=True, exist_ok=True)
        source.write_text("int Library() { return 42; }\n", encoding="utf-8")
        make_source_archive(self.conan_home / "archives" / f"{name}.tgz", dependency, **arguments)

    def remove_existing_archives(self):
        for path in (self.env_dir / "cache/sources").iterdir():
            path.unlink()

    def run_generator(self):
        self.env["FAKE_GRAPH"] = json.dumps(self.graph)
        with mock.patch.dict(os.environ, self.env, clear=True):
            GENERATOR.prepare_bundle(self.root, self.conan_home, self.conan)

    def calls(self):
        if not self.record.exists():
            return []
        return [json.loads(line)["arguments"] for line in self.record.read_text().splitlines()]

    def distribution_snapshot(self):
        verifier = GENERATOR.load_verifier(self.root)
        files = verifier.distribution_files(self.env_dir)
        files["SHA256SUMS"] = self.env_dir / "SHA256SUMS"
        return {name: path.read_bytes() for name, path in files.items()}

    def test_exact_graph_selects_host_test_and_build_without_platform_or_binaries(self):
        self.remove_existing_archives()
        self.prepare_cache_dependency(
            "tool/4.0.0", extra_members=(("toolfixture/es/patches/adjust.patch", b"patch-content\n"),)
        )
        unrelated = self.conan_home / "archives/unrelated.tgz"
        unrelated.write_bytes("与当前图无关的用户缓存".encode())
        self.run_generator()
        saves = [call for call in self.calls() if call[:2] == ["cache", "save"]]
        self.assertEqual({call[2] for call in saves}, {f"{name}#{REVISION}" for name in self.dependencies})
        self.assertTrue(all("*" not in call[2] and ":" not in call[2] for call in saves))
        graph_call = next(call for call in self.calls() if call[:2] == ["graph", "info"])
        self.assertIn("--no-remote", graph_call)
        profiles = json.loads(self.profiles.read_text())
        self.assertEqual(profiles["host"], profiles["build"])
        self.assertTrue(profiles["host"].startswith("include("))
        self.assertNotIn('include("', profiles["host"])
        self.assertIn("[platform_tool_requires]\ncmake/3.29.7", profiles["host"])
        self.assertIn("compiler.cppstd=17", profiles["host"])
        for package in ("abseil", "protobuf", "brpc"):
            self.assertIn(f"{package}/*:compiler.cppstd=20", profiles["host"])
        self.assertFalse((self.env_dir / "cache/sources/cmake-3.29.7.tgz").exists())
        self.assertTrue(unrelated.exists())
        self.assertFalse(any(call[0] in ("install", "source") for call in self.calls()))
        manifest = json.loads((self.env_dir / "cache/Manifest.json").read_text())
        self.assertEqual(len(manifest["dependencies"]), 4)
        self.assertTrue((self.env_dir / "cache/recipes/tool/4.0.0/conanfile.py").is_file())
        self.assertEqual((self.env_dir / "cache/recipes/tool/4.0.0/patches/adjust.patch").read_bytes(),
                         b"patch-content\n")
        self.assertEqual((self.env_dir / "cache/sources/tool-4.0.0.tgz").read_bytes(),
                         (self.conan_home / "archives/tool.tgz").read_bytes())

    def test_existing_matching_archives_are_reused_and_unknown_files_preserved(self):
        unknown = self.env_dir / "cache/recipes/user/keep.txt"
        unknown.parent.mkdir(parents=True)
        unknown.write_text("用户文件\n", encoding="utf-8")
        original = {path.name: path.read_bytes() for path in (self.env_dir / "cache/sources").iterdir()}
        self.run_generator()
        self.assertEqual([call[2] for call in self.calls() if call[:2] == ["cache", "save"]],
                         [f"tool/4.0.0#{REVISION}"])
        for name, content in original.items():
            self.assertEqual((self.env_dir / "cache/sources" / name).read_bytes(), content)
        first = self.distribution_snapshot()
        self.run_generator()
        self.assertEqual(self.distribution_snapshot(), first)
        self.assertEqual(unknown.read_text(), "用户文件\n")

    def test_structurally_valid_archive_with_changed_bytes_is_regenerated(self):
        archive = self.env_dir / "cache/sources/alpha-1.0.0.tgz"
        make_source_archive(archive, "alpha/1.0.0",
                            extra_members=(("alphafixture/s/src/changed.cpp", b"unexpected-content\n"),))
        self.run_generator()
        saves = [call[2] for call in self.calls() if call[:2] == ["cache", "save"]]
        self.assertIn(f"alpha/1.0.0#{REVISION}", saves)
        self.assertEqual(archive.read_bytes(), (self.conan_home / "archives/alpha.tgz").read_bytes())

    def test_missing_source_fails_before_any_archive_save_or_distribution_change(self):
        shutil.rmtree(self.conan_home / "p/gamma/s")
        original = self.distribution_snapshot()
        with self.assertRaisesRegex(ValueError, "gamma/3.0.0.*缺少完整 source.*联网 Conan 缓存"):
            self.run_generator()
        self.assertEqual(self.distribution_snapshot(), original)
        self.assertFalse(any(call[:2] == ["cache", "save"] for call in self.calls()))
        self.assertEqual(list(self.root.glob(".offline-bundle-*")), [])

    def test_empty_or_unfinished_source_fails_before_save(self):
        for kind in ("empty", "dirty"):
            with self.subTest(kind=kind):
                source = self.conan_home / "p/alpha/s"
                if kind == "empty":
                    shutil.rmtree(source)
                    source.mkdir()
                else:
                    self.prepare_cache_dependency("alpha/1.0.0")
                    source.with_name("s.dirty").touch()
                original = self.distribution_snapshot()
                with self.assertRaisesRegex(ValueError, "alpha/1.0.0.*缺少完整 source"):
                    self.run_generator()
                self.assertEqual(self.distribution_snapshot(), original)

    def test_saved_archive_without_source_or_with_binary_fails_without_publishing(self):
        for arguments in ({"source": False}, {"binary": True}):
            with self.subTest(arguments=arguments):
                self.prepare_cache_dependency("tool/4.0.0", **arguments)
                original = self.distribution_snapshot()
                with self.assertRaises(ValueError):
                    self.run_generator()
                self.assertEqual(self.distribution_snapshot(), original)

    def test_save_failure_preserves_previous_bundle(self):
        self.env["FAKE_SAVE_FAILURE"] = f"tool/4.0.0#{REVISION}"
        original = self.distribution_snapshot()
        with self.assertRaisesRegex(ValueError, "模拟 cache save 失败"):
            self.run_generator()
        self.assertEqual(self.distribution_snapshot(), original)

    def test_only_previous_manifest_controlled_obsolete_archive_is_removed(self):
        relative = "cache/sources/old-0.1.tgz"
        make_source_archive(self.env_dir / relative, "old/0.1")
        manifest_path = self.env_dir / "cache/Manifest.json"
        manifest = json.loads(manifest_path.read_text())
        manifest["dependencies"].append({"ref": f"old/0.1#{REVISION}", "archive": relative})
        manifest_path.write_text(json.dumps(manifest), encoding="utf-8")
        user_tarball = self.env_dir / "cache/user-source.tar.gz"
        user_tarball.write_bytes("保留用户原始压缩包".encode())
        self.run_generator()
        self.assertFalse((self.env_dir / relative).exists())
        self.assertEqual(user_tarball.read_bytes(), "保留用户原始压缩包".encode())

    def test_unknown_source_archive_or_unsafe_previous_manifest_is_not_deleted(self):
        for kind in ("unknown", "unsafe"):
            with self.subTest(kind=kind):
                if kind == "unknown":
                    make_source_archive(self.env_dir / "cache/sources/unknown-1.0.tgz", "unknown/1.0")
                else:
                    (self.env_dir / "cache/sources/unknown-1.0.tgz").unlink()
                    path = self.env_dir / "cache/Manifest.json"
                    manifest = json.loads(path.read_text())
                    manifest["dependencies"][0]["archive"] = "../outside.tgz"
                    path.write_text(json.dumps(manifest), encoding="utf-8")
                original = self.distribution_snapshot()
                with self.assertRaises(ValueError):
                    self.run_generator()
                self.assertEqual(self.distribution_snapshot(), original)

    def test_wrong_conan_version_and_missing_explicit_home_fail_before_distribution_change(self):
        original = self.distribution_snapshot()
        self.env["FAKE_CONAN_VERSION"] = "2.28.0"
        with self.assertRaisesRegex(ValueError, "需要 Conan 2.29.1"):
            self.run_generator()
        self.assertEqual(self.distribution_snapshot(), original)
        with self.assertRaisesRegex(ValueError, "缓存不存在或未准备"):
            GENERATOR.prepare_bundle(self.root, self.root / "missing-home", self.conan)

    def test_cli_requires_explicit_conan_home(self):
        result = subprocess.run([sys.executable, str(SCRIPT), "offline-bundle"], capture_output=True, text=True)
        self.assertEqual(result.returncode, 2)
        self.assertIn("--conan-home", result.stderr)


if __name__ == "__main__":
    unittest.main()
