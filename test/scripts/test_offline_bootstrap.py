#!/usr/bin/env python3
"""使用受控外部工具验证离线自举的选择、回滚、幂等和闭包合同。"""

import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from test_offline_verify import REVISION, make_bundle


FAKE_CONAN = '''import json, os, sys
from pathlib import Path


def run():
    arguments = sys.argv[1:]
    origin = "ORIGIN"
    home = Path(os.environ.get("CONAN_HOME", "/missing-conan-home"))
    with open(os.environ["OFFLINE_CALLS"], "a") as output:
        output.write(json.dumps({"tool": "conan", "origin": origin,
                                "arguments": arguments, "home": str(home)}) + "\\n")
    if arguments == ["--version"]:
        version = os.environ.get("FAKE_SYSTEM_VERSION", "2.29.1") if origin == "system" else "2.29.1"
        print("Conan version " + version)
        return 0
    if arguments and arguments[0] == os.environ.get("FAKE_FAIL_ACTION"):
        print("模拟 Conan 准备失败: " + arguments[0], file=sys.stderr)
        return 8
    if arguments[:2] == ["cache", "restore"]:
        if os.environ.get("FAKE_RESTORE_FAIL"):
            print("模拟源码恢复失败", file=sys.stderr)
            return 7
        (home / "p").mkdir(parents=True, exist_ok=True)
        (home / "p/cache.sqlite3").touch()
        archive = Path(arguments[2])
        manifest = json.loads((archive.parent.parent / "Manifest.json").read_text())
        ref = next(entry["ref"] for entry in manifest["dependencies"]
                   if Path(entry["archive"]).name == archive.name)
        registry_path = home / "restored-source-refs.json"
        refs = json.loads(registry_path.read_text()) if registry_path.exists() else []
        registry_path.write_text(json.dumps(sorted(set([*refs, ref]))))
        source = home / "p" / ref.partition("#")[0].replace("/", "-") / "s"
        source.mkdir(parents=True, exist_ok=True)
        (source / "source.txt").write_text("受控完整源码")
    elif arguments[:2] == ["cache", "path"]:
        ref = arguments[2]
        registry_path = home / "restored-source-refs.json"
        refs = json.loads(registry_path.read_text()) if registry_path.exists() else []
        if ref not in refs:
            print("模拟指定 revision 不存在", file=sys.stderr)
            return 6
        source = home / "p" / ref.partition("#")[0].replace("/", "-") / "s"
        if not source.is_dir():
            print("模拟 source 文件夹不存在", file=sys.stderr)
            return 6
        print(json.dumps({"cache_path": str(source)}))
    elif arguments and arguments[0] == "export":
        out = next((value.partition("=")[2] for value in arguments if value.startswith("--out-file=")), None)
        if out is None and "--out-file" in arguments:
            out = arguments[arguments.index("--out-file") + 1]
        if out:
            recipe_path = Path(arguments[1])
            recipe_name = "brpc" if recipe_path.name == "all" else "eigen"
            root = next(parent for parent in recipe_path.parents if (parent / ".offline-env/cache/Manifest.json").exists())
            manifest = json.loads((root / ".offline-env/cache/Manifest.json").read_text())
            # 最小夹具中的两份本地 recipe 分别对应 alpha/beta 源码。
            ref = manifest["dependencies"][0 if recipe_name == "brpc" else 1]["ref"]
            if os.environ.get("FAKE_EXPORT_MISMATCH_NAME") == recipe_name:
                ref = ref.partition("#")[0] + "#" + "f" * 32
            Path(out).write_text(json.dumps({"reference": ref}))
    elif arguments[:2] == ["profile", "detect"]:
        name = next((value.partition("=")[2] for value in arguments if value.startswith("--name=")), None)
        if name is None:
            name = arguments[arguments.index("--name") + 1] if "--name" in arguments else "default"
        profile = home / "profiles" / name
        profile.parent.mkdir(parents=True, exist_ok=True)
        profile.write_text("[settings]\\nos=Linux\\narch=x86_64\\ncompiler=gcc\\ncompiler.version=13\\n"
                           "compiler.libcxx=libstdc++11\\ncompiler.cppstd=17\\nbuild_type=Release\\n")
    elif arguments[:2] == ["graph", "info"]:
        refs = json.loads(os.environ["FAKE_GRAPH_REFS"])
        nodes = {"0": {"ref": "sandbox/0.0.1", "recipe": "Consumer"}}
        nodes.update({str(index): {"ref": ref, "recipe": "Cache", "context": "host"}
                      for index, ref in enumerate(refs, 1)})
        if os.environ.get("FAKE_PLATFORM_REF"):
            nodes["platform"] = {"ref": os.environ["FAKE_PLATFORM_REF"], "recipe": "Platform", "context": "build"}
        graph = json.dumps({"graph": {"nodes": nodes}})
        out = next((value.partition("=")[2] for value in arguments if value.startswith("--out-file=")), None)
        if out is None and "--out-file" in arguments:
            out = arguments[arguments.index("--out-file") + 1]
        if out:
            Path(out).write_text(graph)
        else:
            print(graph)
    return 0


if __name__ == "__main__":
    raise SystemExit(run())
'''


class OfflineBootstrapTest(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="offline-bootstrap-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.env_dir = make_bundle(self.root)
        self.record = self.root / "calls.jsonl"
        self.binary_dir = self.root / "fake-bin"
        self.binary_dir.mkdir()
        # 隔离真实机器上的其它 Conan 候选，保留真正的系统编译与文件工具。
        for name in ("bash", "git", "ninja", "gcc", "g++", "make", "perl", "ar", "as", "ld", "ranlib",
                     "strip", "tar", "gzip", "sha256sum", "uname", "sed", "grep", "awk", "find", "cp",
                     "mv", "mkdir", "mktemp", "tr", "dirname", "cat", "readlink", "rm", "tee", "nproc", "flock"):
            (self.binary_dir / name).symlink_to(shutil.which(name))
        self.env = dict(os.environ, PATH=str(self.binary_dir),
                        OFFLINE_CALLS=str(self.record), DCP_OFFLINE_QUIET="1",
                        FAKE_GRAPH_REFS=json.dumps([f"{name}#{REVISION}" for name in
                                                  ("alpha/1.0.0", "beta/2.0.0", "gamma/3.0.0")]))
        for name in ("CONAN_HOME", "DCP_SYSTEM_CONAN", "DCP_OFFLINE_PYTHON_SITE", "DCP_OFFLINE",
                     "DCP_CONAN_HOST_PROFILE", "DCP_CONAN_BUILD_PROFILE", "DCP_CONAN_LOCKFILE",
                     "DCP_CONAN_LEASE_FD", "DCP_CONAN_LEASE_HOME"):
            self.env.pop(name, None)
        self.write_tool("conan", FAKE_CONAN.replace("ORIGIN", "system"))
        self.write_tool("cmake", 'print("cmake version 3.29.7")\n')
        self.write_python_shim()
        self.dump = self.root / "dump-environment.py"
        self.dump.write_text('import json, os\n'
                             'print("RESULT=" + json.dumps({name: os.environ.get(name) for name in '
                             '("CONAN_HOME", "DCP_OFFLINE", "DCP_SYSTEM_CONAN", "DCP_OFFLINE_PYTHON_SITE", '
                             '"DCP_CONAN_HOST_PROFILE", "DCP_CONAN_BUILD_PROFILE", "DCP_CONAN_LOCKFILE")}))\n')

    def write_tool(self, name, body):
        binary = self.binary_dir / name
        if binary.is_symlink():
            binary.unlink()
        binary.write_text(f"#!{sys.executable}\n" + body, encoding="utf-8")
        binary.chmod(0o755)

    def write_python_shim(self):
        """仅替换 pip 安装效果；解释器版本、核验器和脚本仍由真实 Python 执行。"""
        body = '''import json, os, subprocess, sys
from pathlib import Path

if sys.argv[1:3] == ["-m", "pip"]:
    with open(os.environ["OFFLINE_CALLS"], "a") as output:
        output.write(json.dumps({"tool": "pip", "arguments": sys.argv[3:]}) + "\\n")
    if os.environ.get("FAKE_PIP_FAIL"):
        raise SystemExit(9)
    if sys.argv[3:] == ["--version"]:
        print("pip fixture")
        raise SystemExit(0)
    arguments = sys.argv[3:]
    target = next((item.partition("=")[2] for item in arguments if item.startswith("--target=")), None)
    if target is None:
        target = arguments[arguments.index("--target") + 1]
    module = Path(target) / "conans"
    module.mkdir(parents=True, exist_ok=True)
    (module / "__init__.py").write_text('__version__ = "2.29.1"\\n')
    (module / "conan.py").write_text(CONAN_BODY)
    raise SystemExit(0)
# 测试包装器保持source会话的租约FD，不能用默认close_fds改变正式入口生命周期。
lease = os.environ.get("DCP_CONAN_LEASE_FD", "")
fds = ()
if lease.isdecimal():
    try:
        os.fstat(int(lease))
        fds = (int(lease),)
    except OSError:
        pass
raise SystemExit(subprocess.call([REAL_PYTHON, *sys.argv[1:]], pass_fds=fds))
'''
        body = "CONAN_BODY = " + repr(FAKE_CONAN.replace("ORIGIN", "wheel")) + "\n" + \
               "REAL_PYTHON = " + repr(sys.executable) + "\n" + body
        self.write_tool("python3", body)

    def bootstrap(self):
        command = 'source "$1"\npython3 "$2"'
        return subprocess.run(["bash", "-e", "-c", command, "offline-test", str(self.env_dir / "bootstrap.sh"),
                               str(self.dump)], env=self.env, capture_output=True, text=True, timeout=15)

    def calls(self, tool=None):
        calls = [json.loads(line) for line in self.record.read_text().splitlines()] if self.record.exists() else []
        return [call for call in calls if tool is None or call["tool"] == tool]

    def exported(self, result):
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return json.loads(next(line.removeprefix("RESULT=") for line in result.stdout.splitlines()
                               if line.startswith("RESULT=")))

    def test_reset_waits_until_active_consumer_releases_shared_lease(self):
        exported = self.exported(self.bootstrap())
        home = Path(exported["CONAN_HOME"])
        before = home.stat().st_ino
        holder_code = ("import fcntl,sys; "
                       "f=open(sys.argv[1], 'a+'); fcntl.flock(f,fcntl.LOCK_SH); "
                       "print('ready',flush=True); sys.stdin.read()")
        with subprocess.Popen([sys.executable, "-c", holder_code, str(home) + ".dcp-lease"],
                              stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True) as holder:
            self.assertEqual(holder.stdout.readline().strip(), "ready")
            environment = dict(self.env, DCP_OFFLINE_RESET="1")
            command = ['bash', '-e', '-c', 'source "$1"', 'lease-test', str(self.env_dir / 'bootstrap.sh')]
            with subprocess.Popen(command, env=environment, stdout=subprocess.PIPE,
                                  stderr=subprocess.PIPE, text=True) as reset:
                import time
                time.sleep(0.3)
                self.assertIsNone(reset.poll())
                self.assertEqual(home.stat().st_ino, before)
                holder.stdin.close()
                holder.wait(timeout=3)
                stdout, stderr = reset.communicate(timeout=15)
                self.assertEqual(reset.returncode, 0, stdout + stderr)
        self.assertNotEqual(home.stat().st_ino, before)
        self.assertFalse(any(home.glob("*.staging.*")))

    def test_nested_reset_rejects_its_own_inherited_use_lease(self):
        command = 'source "$1"\nDCP_OFFLINE_RESET=1 bash -e "$1"'
        result = subprocess.run(["bash", "-e", "-c", command, "lease-test", str(self.env_dir / "bootstrap.sh")],
                                env=self.env, capture_output=True, text=True, timeout=15)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("活跃会话", result.stderr)

    def test_matching_system_conan_does_not_require_pip(self):
        self.env["FAKE_PIP_FAIL"] = "1"
        exported = self.exported(self.bootstrap())
        self.assertEqual(exported["DCP_SYSTEM_CONAN"], str(self.binary_dir / "conan"))
        self.assertEqual(exported["DCP_OFFLINE"], "1")
        self.assertEqual(self.calls("pip"), [])
        self.assertTrue(all(call["origin"] == "system" for call in self.calls("conan")))
        self.assertTrue((Path(exported["CONAN_HOME"]) / ".offline-env-cache.sha256").is_file())

    def test_generated_recipe_bytecode_does_not_reprepare_a_warm_cache(self):
        self.exported(self.bootstrap())
        count = len(self.calls())
        bytecode = self.root / "conan/recipes/brpc/all/__pycache__/conanfile.pyc"
        bytecode.parent.mkdir(parents=True)
        bytecode.write_bytes(b"generated")
        self.exported(self.bootstrap())
        later = self.calls()[count:]
        self.assertFalse(any(call["arguments"][:1] == ["export"] for call in later))
        self.assertFalse(any(call["arguments"][:2] == ["profile", "detect"] for call in later))

    def test_wrong_system_version_uses_offline_wheel_then_reuses_installation(self):
        self.env["FAKE_SYSTEM_VERSION"] = "2.9.3"
        first = self.exported(self.bootstrap())
        self.assertTrue(first["DCP_OFFLINE_PYTHON_SITE"])
        pip_installs = [call for call in self.calls("pip") if "install" in call["arguments"]]
        self.assertEqual(len(pip_installs), 1)
        self.assertIn("--no-index", pip_installs[0]["arguments"])
        self.assertTrue(any(call["origin"] == "wheel" and call["arguments"][:2] == ["cache", "restore"]
                            for call in self.calls("conan")))
        self.exported(self.bootstrap())
        self.assertEqual(len([call for call in self.calls("pip") if "install" in call["arguments"]]), 1)

    def test_missing_matching_conan_and_pip_fails_before_cache_changes(self):
        self.env["FAKE_SYSTEM_VERSION"] = "2.9.3"
        self.env["FAKE_PIP_FAIL"] = "1"
        result = self.bootstrap()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("pip", result.stderr)
        self.assertFalse((self.env_dir / "conan-home-v2").exists())
        self.assertFalse(any(call["arguments"][:2] == ["cache", "restore"] for call in self.calls("conan")))

    def test_source_restore_failure_preserves_explicit_home_and_can_retry(self):
        existing = self.root / "custom-conan-home"
        (existing / "profiles").mkdir(parents=True)
        sentinel = existing / "profiles/default"
        sentinel.write_text("用户编译器设置\n", encoding="utf-8")
        self.env["CONAN_HOME"] = str(existing)
        self.env["FAKE_RESTORE_FAIL"] = "1"
        failed = self.bootstrap()
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn("模拟源码恢复失败", failed.stderr)
        self.assertEqual(sentinel.read_text(encoding="utf-8"), "用户编译器设置\n")
        self.assertFalse((existing / ".offline-env-cache.sha256").exists())
        self.env.pop("FAKE_RESTORE_FAIL")
        exported = self.exported(self.bootstrap())
        self.assertEqual(exported["CONAN_HOME"], str(existing))
        self.assertEqual(sentinel.read_text(encoding="utf-8"), "用户编译器设置\n")

    def test_conditional_source_returns_restore_failure_to_caller(self):
        """if source 会抑制 Bash errexit，自举仍须准确向调用者交付失败。"""
        self.env["FAKE_RESTORE_FAIL"] = "1"
        command = 'if source "$1"; then exit 99; else exit 17; fi'
        result = subprocess.run(["bash", "-c", command, "offline-test", str(self.env_dir / "bootstrap.sh")],
                                env=self.env, capture_output=True, text=True)
        self.assertEqual(result.returncode, 17, result.stdout + result.stderr)
        self.assertIn("模拟源码恢复失败", result.stderr)
        self.assertFalse((self.env_dir / "conan-home-v2/.offline-env-cache.sha256").exists())

    def test_repeated_bootstrap_keeps_sources_and_default_profile(self):
        exported = self.exported(self.bootstrap())
        home = Path(exported["CONAN_HOME"])
        default = home / "profiles/default"
        default.write_text("保留原有default\n", encoding="utf-8")
        restore_count = len([call for call in self.calls("conan") if call["arguments"][:2] == ["cache", "restore"]])
        self.exported(self.bootstrap())
        self.assertEqual(default.read_text(encoding="utf-8"), "保留原有default\n")
        self.assertEqual(len([call for call in self.calls("conan") if call["arguments"][:2] == ["cache", "restore"]]),
                         restore_count)

    def test_late_preparation_failure_preserves_previous_completed_cache(self):
        exported = self.exported(self.bootstrap())
        home = Path(exported["CONAN_HOME"])
        marker = home / ".offline-env-cache.sha256"
        previous_digest = marker.read_bytes()
        sentinel = home / "p/retained-package.txt"
        sentinel.write_text("已有缓存\n", encoding="utf-8")
        self.env["DCP_OFFLINE_RESET"] = "1"
        self.env["FAKE_FAIL_ACTION"] = "remote"
        failed = self.bootstrap()
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn("模拟 Conan 准备失败", failed.stderr)
        self.assertEqual(marker.read_bytes(), previous_digest)
        self.assertEqual(sentinel.read_text(encoding="utf-8"), "已有缓存\n")

    def test_outdated_compiler_cmake_or_perl_fails_before_source_restore(self):
        for name, output, diagnostic in (("gcc", "12.4.0", "gcc >=13"),
                                         ("g++", "12.4.0", "g++ >=13"),
                                         ("cmake", "cmake version 3.15.9", "CMake >=3.16"),
                                         ("perl", "v5.8.9", "Perl >=5.10")):
            with self.subTest(tool=name):
                binary = self.binary_dir / name
                original_link = binary.readlink() if binary.is_symlink() else None
                original_content = binary.read_bytes() if original_link is None else None
                self.write_tool(name, f"print({output!r})\n")
                try:
                    result = self.bootstrap()
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn(diagnostic, result.stderr)
                    self.assertFalse(any(call["arguments"][:2] == ["cache", "restore"]
                                         for call in self.calls("conan")))
                finally:
                    if original_link is not None:
                        binary.unlink()
                        binary.symlink_to(original_link)
                    else:
                        binary.write_bytes(original_content)

    def test_generated_profile_reports_exact_system_cmake_version(self):
        exported = self.exported(self.bootstrap())
        self.assertEqual(exported["DCP_CONAN_HOST_PROFILE"], exported["DCP_CONAN_BUILD_PROFILE"])
        profile = Path(exported["DCP_CONAN_HOST_PROFILE"])
        self.assertEqual(profile.parent, Path(exported["CONAN_HOME"]) / "profiles")
        content = profile.read_text()
        self.assertIn("[platform_tool_requires]", content)
        self.assertIn("cmake/3.29.7", content)
        self.assertNotIn("cmake/[", content)
        self.assertIn("compiler.cppstd=17\n", content)
        for package in ("abseil", "protobuf", "brpc"):
            self.assertIn(f"{package}/*:compiler.cppstd=20\n", content)

    def test_actual_dependency_graph_requires_strict_cpp20_for_shared_abseil_chain(self):
        refs = [f"{name}/1.0.0#{REVISION}" for name in ("abseil", "protobuf", "brpc")]
        manifest = self.root / "standards-manifest.json"
        manifest.write_text(json.dumps({"dependencies": [{"ref": ref} for ref in refs]}))
        graph_path = self.root / "standards-graph.json"
        nodes = {str(index): {"ref": ref, "recipe": "Cache", "settings": {"compiler.cppstd": "20"}}
                 for index, ref in enumerate(refs)}

        def check_graph():
            graph_path.write_text(json.dumps({"graph": {"nodes": nodes}}))
            return subprocess.run([sys.executable, str(self.env_dir / "runtime.py"), "graph",
                                   str(graph_path), str(manifest), "3.29.7"], capture_output=True, text=True)

        result = check_graph()
        self.assertEqual(result.returncode, 0, result.stderr)
        for node in nodes.values():
            for standard in ("17", "gnu20", None):
                with self.subTest(package=node["ref"], standard=standard):
                    node["settings"]["compiler.cppstd"] = standard
                    result = check_graph()
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("依赖必须实际使用严格 C++20", result.stderr)
                    self.assertIn(node["ref"], result.stderr)
            node["settings"]["compiler.cppstd"] = "20"

    def test_marker_cache_repairs_missing_dirty_or_wrong_revision_sources(self):
        exported = self.exported(self.bootstrap())
        home = Path(exported["CONAN_HOME"])
        self.env["CONAN_HOME"] = str(home)
        sentinel = home / "保留已有binary"
        sentinel.write_text("二进制缓存不丢失")
        source = home / "p/alpha-1.0.0/s"
        registry = home / "restored-source-refs.json"
        for damage in ("missing", "empty", "nested_empty", "dirty", "revision"):
            with self.subTest(damage=damage):
                if damage == "missing":
                    shutil.rmtree(source)
                elif damage == "empty":
                    for file in source.iterdir():
                        file.unlink()
                elif damage == "nested_empty":
                    (source / "source.txt").unlink()
                    (source / "src/empty").mkdir(parents=True)
                elif damage == "dirty":
                    source.with_name(source.name + ".dirty").touch()
                else:
                    refs = json.loads(registry.read_text())
                    registry.write_text(json.dumps([ref.replace(REVISION, "f" * 32)
                                                    if ref.startswith("alpha/") else ref for ref in refs]))
                count = len([call for call in self.calls("conan") if call["arguments"][:2] == ["cache", "restore"]])
                self.exported(self.bootstrap())
                self.assertGreater(len([call for call in self.calls("conan")
                                        if call["arguments"][:2] == ["cache", "restore"]]), count)
                self.assertTrue((source / "source.txt").is_file())
                self.assertFalse(source.with_name(source.name + ".dirty").exists())
                self.assertEqual(sentinel.read_text(), "二进制缓存不丢失")

    def test_offline_lock_pins_all_source_revisions(self):
        exported = self.exported(self.bootstrap())
        lockfile = Path(exported["DCP_CONAN_LOCKFILE"])
        lock = json.loads(lockfile.read_text())
        expected = set(json.loads(self.env["FAKE_GRAPH_REFS"]))
        self.assertEqual(lock["version"], "0.5")
        self.assertEqual(set(lock["requires"]), expected)
        self.assertEqual(set(lock["build_requires"]), expected)

    def test_changed_local_recipe_requires_refreshed_bundle_before_completion(self):
        for name in ("brpc", "eigen"):
            with self.subTest(recipe=name):
                home = self.root / ("changed-recipe-" + name)
                self.env["CONAN_HOME"] = str(home)
                self.env["FAKE_EXPORT_MISMATCH_NAME"] = name
                failed = self.bootstrap()
                self.assertNotEqual(failed.returncode, 0)
                self.assertIn("本地 " + name + " recipe 与受控分发不一致", failed.stderr)
                self.assertIn("刷新离线分发", failed.stderr)
                self.assertIn("#" + "f" * 32, failed.stderr)
                self.assertFalse((home / ".offline-env-cache.sha256").exists())
                self.env.pop("FAKE_EXPORT_MISMATCH_NAME")
                self.exported(self.bootstrap())
                self.assertTrue((home / ".offline-env-cache.sha256").is_file())

    def test_changed_local_recipe_rejects_stale_lock_in_existing_cache(self):
        exported = self.exported(self.bootstrap())
        home = Path(exported["CONAN_HOME"])
        marker = home / ".offline-env-cache.sha256"
        previous_marker = marker.read_bytes()
        previous_modified = marker.stat().st_mtime_ns
        self.env["FAKE_EXPORT_MISMATCH_NAME"] = "brpc"
        recipe = self.root / "conan/recipes/brpc/all/conanfile.py"
        recipe.write_text(recipe.read_text() + "# 本地规则已更改\n")
        failed = self.bootstrap()
        self.assertNotEqual(failed.returncode, 0)
        self.assertIn("刷新离线分发", failed.stderr)
        self.assertEqual(marker.read_bytes(), previous_marker)
        self.assertEqual(marker.stat().st_mtime_ns, previous_modified)

    def test_document_checksum_changes_preserve_binary_cache_and_sources(self):
        exported = self.exported(self.bootstrap())
        home = Path(exported["CONAN_HOME"])
        sentinel = home / "保留已有binary"
        sentinel.write_text("二进制缓存不丢失")
        checksum = self.env_dir / "SHA256SUMS"
        # 非 cache 资产更新不会更换源码世代；静态核验仍由核验器执行。
        readme = self.env_dir / "README.md"
        readme.write_text("文档补充\n")
        lines = checksum.read_text().splitlines()
        lines.append(hashlib.sha256(readme.read_bytes()).hexdigest() + "  ./README.md")
        checksum.write_text("\n".join(lines) + "\n")
        count = len([call for call in self.calls("conan") if call["arguments"][:2] == ["cache", "restore"]])
        self.exported(self.bootstrap())
        self.assertEqual(len([call for call in self.calls("conan") if call["arguments"][:2] == ["cache", "restore"]]), count)
        self.assertEqual(sentinel.read_text(), "二进制缓存不丢失")

    def closure(self):
        return subprocess.run(["bash", str(self.env_dir / "verify-closure.sh")], env=self.env,
                              capture_output=True, text=True)

    def test_closure_uses_fresh_home_and_no_remote(self):
        result = self.closure()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        graph_calls = [call for call in self.calls("conan") if call["arguments"][:2] == ["graph", "info"]]
        self.assertTrue(graph_calls)
        self.assertTrue(all("--no-remote" in call["arguments"] for call in graph_calls))
        self.assertTrue(all("--build=missing" in call["arguments"] for call in graph_calls))
        self.assertTrue(all("--lockfile" in call["arguments"] and "--lockfile-partial" in call["arguments"]
                            for call in graph_calls))
        self.assertTrue(all(call["home"] != str(self.env_dir / "conan-home-v2") for call in graph_calls))

    def test_closure_rejects_missing_transitive_dependency_and_revision(self):
        expected = json.loads(self.env["FAKE_GRAPH_REFS"])
        for invalid in ([*expected, f"missing/1.2.3#{REVISION}"],
                        [f"alpha/1.0.0#{'f' * 32}", *expected[1:]]):
            with self.subTest(refs=invalid):
                self.env["FAKE_GRAPH_REFS"] = json.dumps(invalid)
                result = self.closure()
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(invalid[0] if len(invalid) == len(expected) else invalid[-1], result.stderr)

    def test_closure_accepts_exact_system_cmake_platform_revision(self):
        self.env["FAKE_PLATFORM_REF"] = "cmake/3.29.7#platform"
        result = self.closure()
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.env["FAKE_PLATFORM_REF"] = "cmake/3.29.6#platform"
        result = self.closure()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("cmake/3.29.6#platform", result.stderr)


if __name__ == "__main__":
    unittest.main()
