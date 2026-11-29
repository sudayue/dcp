#!/usr/bin/env python3
"""离线源码分发包的清单、归档和校验覆盖合同。"""

import hashlib
import io
import json
import pathlib
import shutil
import subprocess
import tarfile
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
ENV_SOURCE = ROOT / ".offline-env"
SANDBOX_CONANFILE = '''from conan import ConanFile


class SandboxConan(ConanFile):
    name = "sandbox"
    version = "0.0.1"
    requires = (
        "alpha/1.0.0",
        "beta/2.0.0",
    )
    test_requires = (
        "gamma/3.0.0",
    )
'''
REVISION = "0123456789abcdef0123456789abcdef"


def make_source_archive(path, ref, *, source=True, binary=False, extra_members=()):
    """构造 Conan 原生 cache save 的 recipe/source 归档，不依赖历史缓存。"""
    dependency, _, revision = ref.partition("#")
    revision = revision or REVISION
    folder = dependency.split("/")[0] + "fixture"
    packages = {}
    if binary:
        packages["binary-id"] = {"revisions": {"binary-revision": {"package_folder": folder + "binary"}}}
    listing = {dependency: {"revisions": {revision: {"recipe_folder": folder, "packages": packages}}}}
    members = [("pkglist.json", json.dumps(listing).encode()),
               (f"{folder}/e/conanfile.py", b"from conan import ConanFile\n")]
    if source:
        members.append((f"{folder}/s/src/library.cpp", b"int Library() { return 42; }\n"))
    members.extend(extra_members)
    with tarfile.open(path, "w:gz") as archive:
        for name, payload in members:
            member = tarfile.TarInfo(name)
            member.size = len(payload)
            archive.addfile(member, io.BytesIO(payload))


def write_sha256sums(env_dir, *, exclude=()):
    lines = []
    for file_path in sorted(env_dir.rglob("*")):
        relative = file_path.relative_to(env_dir).as_posix()
        if not file_path.is_file() or relative == "SHA256SUMS" or relative in exclude:
            continue
        digest = hashlib.sha256(file_path.read_bytes()).hexdigest()
        lines.append(f"{digest}  ./{relative}")
    (env_dir / "SHA256SUMS").write_text("\n".join(lines) + "\n", encoding="utf-8")


def make_bundle(root, dependencies=("alpha/1.0.0", "beta/2.0.0", "gamma/3.0.0"),
                conanfile=SANDBOX_CONANFILE):
    """复制真实入口与核验器，其余内容只提供校验所需的最小源码闭包。"""
    env_dir = root / ".offline-env"
    (root / "conanfile.py").write_text(conanfile, encoding="utf-8")
    (root / "VERSION").write_text("0.0.1\n", encoding="utf-8")
    version = root / "conan/CONAN_VERSION"
    version.parent.mkdir(parents=True)
    shutil.copy2(ROOT / "conan/CONAN_VERSION", version)
    preparation = root / "scripts/build/dependencies.py"
    preparation.parent.mkdir(parents=True)
    shutil.copy2(ROOT / "scripts/build/dependencies.py", preparation)
    shutil.copy2(ROOT / "scripts/build/cache_lease.py", preparation.with_name("cache_lease.py"))
    for name in ("brpc/all", "eigen"):
        recipe = root / "conan/recipes" / name / "conanfile.py"
        recipe.parent.mkdir(parents=True)
        recipe.write_text("from conan import ConanFile\n", encoding="utf-8")
    for name in ("bootstrap.sh", "cache-lease.sh", "bin/conan", "verify.sh", "verify.py", "verify-closure.sh", "runtime.py",
                 "profiles/linux-gcc", "profiles/linux-gcc-release"):
        target = env_dir / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(ENV_SOURCE / name, target)
    wheel = env_dir / "conan/conan-2.29.1-py3-none-any.whl"
    wheel.parent.mkdir(parents=True)
    wheel.touch()
    sources = env_dir / "cache/sources"
    sources.mkdir(parents=True)
    entries = []
    for dependency in dependencies:
        name, version_text = dependency.split("/")
        relative = f"cache/sources/{name}-{version_text}.tgz"
        make_source_archive(env_dir / relative, dependency)
        entries.append({"ref": f"{dependency}#{REVISION}", "archive": relative})
    (env_dir / "cache/Manifest.json").write_text(
        json.dumps({"schema_version": 1, "dependencies": entries}, indent=2) + "\n", encoding="utf-8")
    write_sha256sums(env_dir)
    return env_dir


class OfflineVerifyTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="offline-verify-")
        self.addCleanup(temporary.cleanup)
        self.root = pathlib.Path(temporary.name)

    def build_sandbox(self, **arguments):
        self.env_dir = make_bundle(self.root, **arguments)

    def run_verify(self):
        return subprocess.run(["bash", str(self.env_dir / "verify.sh")], capture_output=True,
                              text=True, cwd=self.env_dir)

    def test_complete_source_bundle_passes(self):
        self.build_sandbox()
        result = self.run_verify()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_requires_and_test_requires_need_manifest_entries(self):
        dependencies = ("alpha/1.0.0", "beta/2.0.0", "gamma/3.0.0")
        for missing in ("beta/2.0.0", "gamma/3.0.0"):
            with self.subTest(missing=missing), tempfile.TemporaryDirectory() as directory:
                self.env_dir = make_bundle(pathlib.Path(directory),
                                           dependencies=tuple(item for item in dependencies if item != missing))
                result = self.run_verify()
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(missing, result.stderr)

    def test_sdk_shared_requirements_remain_in_source_archive_closure(self):
        self.build_sandbox(conanfile="SDK_DEPENDENCIES = {}\n")
        shared = self.root / "sdk/conan/dependencies.py"
        shared.parent.mkdir(parents=True)
        shared.write_text('REQUIRES = ("alpha/1.0.0", "delta/4.0.0")\n')
        result = self.run_verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("delta/4.0.0", result.stderr)

    def test_dynamic_fixed_override_requires_manifest_entry(self):
        conanfile = SANDBOX_CONANFILE + '''
    def requirements(self):
        self.requires("delta/4.0.0", override=True)
'''
        self.build_sandbox(conanfile=conanfile)
        result = self.run_verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("delta/4.0.0", result.stderr)

    def test_extra_dependency_passes_without_fixed_count(self):
        conanfile = SANDBOX_CONANFILE.replace('"beta/2.0.0",', '"beta/2.0.0",\n        "delta/4.0.0",')
        self.build_sandbox(dependencies=("alpha/1.0.0", "beta/2.0.0", "gamma/3.0.0", "delta/4.0.0"),
                           conanfile=conanfile)
        result = self.run_verify()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_recipe_without_source_fails_even_with_valid_checksum(self):
        self.build_sandbox()
        make_source_archive(self.env_dir / "cache/sources/alpha-1.0.0.tgz", "alpha/1.0.0", source=False)
        write_sha256sums(self.env_dir)
        result = self.run_verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("alpha-1.0.0.tgz", result.stderr)
        self.assertIn("source", result.stderr)

    def test_recipe_revision_must_match_manifest(self):
        self.build_sandbox()
        make_source_archive(self.env_dir / "cache/sources/alpha-1.0.0.tgz", "alpha/1.0.0#" + "f" * 32)
        write_sha256sums(self.env_dir)
        result = self.run_verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("alpha/1.0.0", result.stderr)

    def test_binary_package_metadata_or_content_fails(self):
        for binary, extra in ((True, ()), (False, (("alphafixture/p/lib/libalpha.a", b"binary"),)),
                              (False, (("b/build/CMakeCache.txt", b"build"),))):
            with self.subTest(binary=binary, extra=extra), tempfile.TemporaryDirectory() as directory:
                self.env_dir = make_bundle(pathlib.Path(directory))
                make_source_archive(self.env_dir / "cache/sources/alpha-1.0.0.tgz", "alpha/1.0.0",
                                    binary=binary, extra_members=extra)
                write_sha256sums(self.env_dir)
                result = self.run_verify()
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("alpha-1.0.0.tgz", result.stderr)

    def test_checksum_requires_coverage_and_detects_changed_source(self):
        self.build_sandbox()
        archive = "cache/sources/alpha-1.0.0.tgz"
        write_sha256sums(self.env_dir, exclude=(archive,))
        result = self.run_verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(archive, result.stderr)
        write_sha256sums(self.env_dir)
        with (self.env_dir / archive).open("ab") as output:
            output.write(b"changed")
        self.assertNotEqual(self.run_verify().returncode, 0)

    def test_new_controlled_file_requires_checksum(self):
        self.build_sandbox()
        (self.env_dir / "cache/source-provenance.txt").write_text("新增来源说明\n", encoding="utf-8")
        result = self.run_verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("source-provenance.txt", result.stderr)

    def test_user_archives_and_runtime_files_are_outside_distribution(self):
        self.build_sandbox()
        for name in ("cache/eigen-3.3.8.tar.gz", "cache/hdf5-1.14.6.tar.gz", "cache/netcdf-c-4.9.2.tar.gz",
                     "conan-home-v2/remotes.json", "python-site-3.12/conans/__init__.py"):
            target = self.env_dir / name
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_text("本机运行内容\n", encoding="utf-8")
        result = self.run_verify()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
