#!/usr/bin/env python3
"""离线依赖闭包静态校验测试（C09.1-06 verify.sh 合同）。"""

import hashlib
import io
import pathlib
import re
import shutil
import subprocess
import tarfile
import tempfile
import unittest


ROOT = pathlib.Path(__file__).resolve().parents[2]
VERIFY_SH = ROOT / ".offline-env" / "verify.sh"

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


def make_source_archive(path):
    """构造最小合法的 Conan source cache 归档（含 recipe，不含 binary）。"""
    with tarfile.open(path, "w:gz") as archive:
        payload = b"from conan import ConanFile\n"
        member = tarfile.TarInfo("sandboxhash/e/conanfile.py")
        member.size = len(payload)
        archive.addfile(member, io.BytesIO(payload))


def write_sha256sums(env_dir):
    lines = []
    for file_path in sorted(env_dir.rglob("*")):
        if not file_path.is_file() or file_path.name == "SHA256SUMS":
            continue
        digest = hashlib.sha256(file_path.read_bytes()).hexdigest()
        relative = file_path.relative_to(env_dir)
        lines.append(f"{digest}  ./{relative.as_posix()}")
    (env_dir / "SHA256SUMS").write_text("\n".join(lines) + "\n", encoding="utf-8")


class OfflineVerifyTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="offline-verify-")
        self.addCleanup(self.temporary.cleanup)
        self.sandbox_root = pathlib.Path(self.temporary.name)
        self.env_dir = self.sandbox_root / ".offline-env"

    def build_sandbox(self, dependencies=("alpha/1.0.0", "beta/2.0.0", "gamma/3.0.0"), conanfile=SANDBOX_CONANFILE):
        (self.sandbox_root / "conanfile.py").write_text(conanfile, encoding="utf-8")
        for required in (
            "bootstrap.sh",
            "bin/conan",
            "profiles/linux-gcc",
            "profiles/linux-gcc-release",
            "conan/conan-2.29.1-py3-none-any.whl",
        ):
            file_path = self.env_dir / required
            file_path.parent.mkdir(parents=True, exist_ok=True)
            file_path.write_text("", encoding="utf-8")
        shutil.copy(VERIFY_SH, self.env_dir / "verify.sh")
        sources_dir = self.env_dir / "cache" / "sources"
        sources_dir.mkdir(parents=True, exist_ok=True)
        for dependency in dependencies:
            name, version = dependency.split("/")
            make_source_archive(sources_dir / f"{name}-{version}.tgz")
        write_sha256sums(self.env_dir)

    def run_verify(self):
        return subprocess.run(
            ["bash", str(self.env_dir / "verify.sh")],
            capture_output=True,
            text=True,
            cwd=self.env_dir,
        )

    def test_verify_sh_has_no_fixed_archive_count(self):
        """verify.sh 不得包含固定 source archive 数量判断（禁止 14 → 15 式合同）。"""
        content = VERIFY_SH.read_text(encoding="utf-8")
        self.assertNotRegex(content, r"SOURCE_ARCHIVES\[@\]\}\s+-ne\s+\d+")
        self.assertNotRegex(content, r"预期\s*\d+\s*个")

    def test_complete_bundle_passes(self):
        """requires + test_requires 全部有归档与 checksum 时校验通过。"""
        self.build_sandbox()
        result = self.run_verify()
        self.assertEqual(result.returncode, 0, msg=result.stderr)

    def test_missing_requires_archive_fails(self):
        """缺任一 requires direct dependency 的 source 归档时校验失败。"""
        self.build_sandbox(dependencies=("alpha/1.0.0", "gamma/3.0.0"))
        result = self.run_verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("beta/2.0.0", result.stderr)

    def test_missing_test_requires_archive_fails(self):
        """遗漏 test_requires（例如 gtest 类测试依赖）的 source 归档时校验失败。"""
        self.build_sandbox(dependencies=("alpha/1.0.0", "beta/2.0.0"))
        result = self.run_verify()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("gamma/3.0.0", result.stderr)

    def test_extra_require_passes_without_count_failure(self):
        """加入额外合法 require 后不因数量变化失败，只按闭包完整性判断。"""
        conanfile = SANDBOX_CONANFILE.replace(
            '"beta/2.0.0",', '"beta/2.0.0",\n        "delta/4.0.0",'
        )
        self.build_sandbox(
            dependencies=("alpha/1.0.0", "beta/2.0.0", "gamma/3.0.0", "delta/4.0.0"),
            conanfile=conanfile,
        )
        result = self.run_verify()
        self.assertEqual(result.returncode, 0, msg=result.stderr)


if __name__ == "__main__":
    unittest.main()
