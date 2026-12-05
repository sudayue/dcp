#!/usr/bin/env python3
"""验证独立 Model 包的完整导出、安全展开和跨安装根导入行为。"""

from concurrent.futures import ThreadPoolExecutor
import errno
import io
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import threading
import time
import unittest
from unittest import mock

sys.dont_write_bytecode = True
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "scripts/deploy"))

import component_manager as manager
import model_import
import plugin_transfer as transfer
import test_package_install as fixtures


COMPATIBILITY = {"dcp_version": "2.0.0", "rpc_version": 18, "system": "Linux", "arch": "x86_64"}


class PluginArchiveContractTest(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="dcp-plugin-transfer-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.prefix = self.root / "installed"
        self.prefix.mkdir()
        self.model = self.root / "original"
        (self.model / "lib").mkdir(parents=True)
        self.metadata = {"name": "am_bellhop_kylin_lib_IOA", "function_type": "PROPOGATION",
                         "model_version": "V1.5", "version": "V1.1"}
        (self.model / "model_info.json").write_text(json.dumps(self.metadata), encoding="utf-8")
        (self.model / "lib/model.so.1").write_bytes(b"\x7fELFtest-model")
        (self.model / "lib/model.so").symlink_to(self.model / "lib/model.so.1")
        (self.model / "resources").mkdir()
        (self.model / "resources/table.bin").write_bytes(b"\x00\xffmodel-resource")
        self.profile = {"plugin_id": "model.propogation.1", "version": "1.5",
                        "runtime_compatibility": COMPATIBILITY}
        self.model_spec = {"type": "model", "description": self.profile,
                           "model_dir": self.model, "program": self.prefix / "plugins/model/bin/dcp_plugin_model"}
    def test_default_model_export_has_one_archive_per_instance_and_result_manifest(self):
        result = transfer.export_plugins(self.prefix, {"ocean": self.model_spec, "ocean_01": self.model_spec})
        directory = Path(result["directory"])
        self.assertTrue(result["completed"], result)
        self.assertTrue(result["finished"])
        self.assertEqual(result["requested_instances"], ["ocean", "ocean_01"])
        self.assertEqual(directory.parent, self.prefix / "exports")
        self.assertRegex(directory.name, r"^dcp_plugins_\d{8}_\d{6}_\d{6}$")
        self.assertEqual(result["instances"], ["ocean", "ocean_01"])
        archives = sorted(directory.glob("*.tar.gz"))
        self.assertEqual([path.name for path in archives],
                         ["dcp_plugin_model_ocean_01_v1.5.tar.gz", "dcp_plugin_model_ocean_v1.5.tar.gz"])
        self.assertEqual(json.loads((directory / "export_result.json").read_text()), result)
        for archive in archives:
            with transfer.plugin_source(archive) as (payload, description):
                self.assertEqual(description["compatibility"], COMPATIBILITY)
                self.assertEqual(description["format_version"], 1)
                self.assertEqual(description["type"], "model")
                self.assertEqual((payload / "model_info.json").read_bytes(),
                                 (self.model / "model_info.json").read_bytes())
                self.assertEqual(os.readlink(payload / "lib/model.so"), "model.so.1")
                self.assertEqual((payload / "resources/table.bin").read_bytes(), b"\x00\xffmodel-resource")
            self.assertFalse(payload.exists())
        self.assertEqual(os.readlink(self.model / "lib/model.so"), str(self.model / "lib/model.so.1"))
        self.assertEqual(set(transfer.import_sources(directory)), set(archives))

    def test_non_model_export_is_rejected_before_creating_any_output_directory(self):
        for component in ("acoustic", "unknown", None):
            with self.subTest(component=component):
                specifications = {"ocean": self.model_spec, "sound": {"type": component}}
                with self.assertRaisesRegex(ValueError, "仅支持导出 Model"):
                    transfer.export_plugins(self.prefix, specifications)
                self.assertFalse((self.prefix / "exports").exists())
                backup = self.root / "backup"
                with self.assertRaisesRegex(ValueError, "仅支持导出 Model"):
                    transfer.export_plugins(self.prefix, specifications, backup)
                self.assertFalse(backup.exists())

    def test_export_preserves_links_to_the_package_root_without_recursing(self):
        (self.model / "root_alias").symlink_to(".")
        (self.model / "lib/root_alias").symlink_to("..")
        result = transfer.export_plugins(self.prefix, {"ocean": self.model_spec})
        self.assertTrue(result["completed"], result)
        archive = Path(result["directory"]) / result["packages"][0]["path"]
        with transfer.plugin_source(archive) as (payload, description):
            self.assertEqual(os.readlink(payload / "root_alias"), ".")
            self.assertEqual(os.readlink(payload / "lib/root_alias"), "..")
            self.assertEqual((payload / "root_alias").resolve(), payload)
            self.assertEqual((payload / "lib/root_alias").resolve(), payload)
            self.assertEqual((payload / "root_alias/resources/table.bin").read_bytes(), b"\x00\xffmodel-resource")
            self.assertEqual(len([entry for entry in description["files"] if "root_alias" in entry["path"]]), 2)

    def test_custom_parent_preserves_separate_instances_and_renamed_archive_identity(self):
        output = self.root / "backup"
        result = transfer.export_plugins(self.prefix, {"ocean": self.model_spec, "ocean_01": self.model_spec}, output)
        self.assertEqual(Path(result["directory"]).parent, output)
        self.assertEqual(len(list(Path(result["directory"]).glob("*.tar.gz"))), 2)
        first = Path(result["directory"]) / result["packages"][0]["path"]
        renamed = self.root / "arbitrary-backup.tgz"
        shutil.copy2(first, renamed)
        with transfer.plugin_source(renamed) as (_, description):
            self.assertEqual(description["plugin_id"], "model.propogation.1")
            self.assertEqual(description["version"], "1.5")
            self.assertEqual(description["source_instance_name"], "ocean")


    def test_original_model_layout_keeps_a_business_plugin_json_as_plain_payload(self):
        business = b'{"business":"original-model-resource","format_version":99}'
        (self.model / "plugin.json").write_bytes(business)
        with transfer.plugin_source(self.model) as (payload, description):
            self.assertEqual(payload, self.model)
            self.assertIsNone(description)
            self.assertEqual((payload / "plugin.json").read_bytes(), business)
        exported = transfer.export_plugins(self.prefix, {"ocean": self.model_spec})
        archive = Path(exported["directory"]) / exported["packages"][0]["path"]
        with transfer.plugin_source(archive) as (payload, description):
            self.assertEqual(description["type"], "model")
            self.assertEqual((payload / "plugin.json").read_bytes(), business)

    def test_interrupted_export_reports_unfinished_batch_and_keeps_completed_package_importable(self):
        original = transfer._export_specification
        def interrupt_second(name, specification, directory):
            if name == "second":
                raise KeyboardInterrupt()
            return original(name, specification, directory)
        with mock.patch.object(transfer, "_export_specification", side_effect=interrupt_second):
            with self.assertRaises(KeyboardInterrupt):
                transfer.export_plugins(self.prefix, {"first": self.model_spec, "second": self.model_spec})
        directories = list((self.prefix / "exports").glob("dcp_plugins_*"))
        self.assertEqual(len(directories), 1)
        directory = directories[0]
        result = json.loads((directory / "export_result.json").read_text())
        self.assertFalse(result["finished"])
        self.assertFalse(result["completed"])
        self.assertEqual(result["requested_instances"], ["first", "second"])
        self.assertEqual(result["instances"], ["first"])
        self.assertEqual([row["source_instance_name"] for row in result["packages"]], ["first"])
        completed = directory / "dcp_plugin_model_first_v1.5.tar.gz"
        self.assertEqual(transfer.import_sources(directory), [completed])
        with transfer.plugin_source(completed) as (_, description):
            self.assertEqual(description["source_instance_name"], "first")

    def test_failed_instance_retains_other_complete_packages_and_records_reason(self):
        broken = self.root / "broken-model"
        shutil.copytree(self.model, broken, symlinks=True)
        (broken / "lib/model.so").unlink()
        (broken / "lib/model.so").symlink_to("missing.so")
        broken_spec = {**self.model_spec, "model_dir": broken}
        result = transfer.export_plugins(self.prefix, {"bad": broken_spec, "good": self.model_spec})
        self.assertFalse(result["completed"])
        self.assertTrue(result["finished"])
        self.assertEqual(result["requested_instances"], ["bad", "good"])
        self.assertEqual(result["instances"], ["good"])
        self.assertEqual(set(result["errors"]), {"bad"})
        directory = Path(result["directory"])
        self.assertEqual([path.name for path in directory.glob("*.tar.gz")],
                         ["dcp_plugin_model_good_v1.5.tar.gz"])
        self.assertEqual(len(transfer.import_sources(directory)), 1)
        self.assertEqual(list(directory.glob(".plugin-export-*")), [])

    def test_export_rejects_nested_output_without_modifying_source(self):
        before = {path.relative_to(self.model) for path in self.model.rglob("*")}
        with self.assertRaisesRegex(ValueError, "导出目录"):
            transfer.export_plugins(self.prefix, {"ocean": self.model_spec}, self.model / "backup")
        self.assertEqual({path.relative_to(self.model) for path in self.model.rglob("*")}, before)

    def test_export_write_failure_does_not_publish_partial_archive(self):
        original = tarfile.TarFile.addfile
        count = []
        def fail(archive, member, fileobj=None):
            count.append(member.name)
            if len(count) == 3:
                raise OSError("注入导出写盘失败")
            return original(archive, member, fileobj)
        with mock.patch.object(tarfile.TarFile, "addfile", new=fail):
            result = transfer.export_plugins(self.prefix, {"ocean": self.model_spec})
        self.assertFalse(result["completed"])
        directory = Path(result["directory"])
        self.assertEqual(list(directory.glob("*.tar.gz")), [])
        self.assertEqual(list(directory.glob(".plugin-export-*")), [])
        self.assertIn("写盘失败", result["errors"]["ocean"])

    def test_export_rejects_special_file_and_unknown_compatibility(self):
        os.mkfifo(self.model / "named-pipe")
        result = transfer.export_plugins(self.prefix, {"ocean": self.model_spec})
        self.assertFalse(result["completed"])
        self.assertEqual(list(Path(result["directory"]).glob("*.tar.gz")), [])
        (self.model / "named-pipe").unlink()
        profile = {key: value for key, value in self.profile.items() if key != "runtime_compatibility"}
        result = transfer.export_plugins(self.prefix, {"ocean": {**self.model_spec, "description": profile}})
        self.assertFalse(result["completed"])
        self.assertIn("兼容摘要", result["errors"]["ocean"])

    def test_raw_model_directory_and_bare_or_wrapped_tar_remain_readable(self):
        with transfer.plugin_source(self.model) as (payload, description):
            self.assertEqual(payload, self.model)
            self.assertIsNone(description)
        # 原始包中绝对内链在迁移时归一；外部归档只能使用相对内链。
        (self.model / "lib/model.so").unlink()
        (self.model / "lib/model.so").symlink_to("model.so.1")
        for suffix, mode, wrapper in ((".tar", "w", "."), (".tgz", "w:gz", "original")):
            archive = self.root / ("raw" + suffix)
            with tarfile.open(archive, mode) as stream:
                stream.add(self.model, arcname=wrapper)
            with transfer.plugin_source(archive) as (payload, description):
                self.assertIsNone(description)
                self.assertEqual((payload / "lib/model.so").read_bytes(), b"\x7fELFtest-model")

    def test_unsafe_tar_members_are_rejected_before_following_links(self):
        outside = self.root / "escaped"
        attacks = [(str(outside), tarfile.REGTYPE, ""), ("../escaped", tarfile.REGTYPE, ""),
                   ("model/model_info.json", tarfile.REGTYPE, ""),
                   ("model/lib/hard.so", tarfile.LNKTYPE, "model/lib/model.so"),
                   ("model/lib/device", tarfile.CHRTYPE, ""), ("model/lib/pipe", tarfile.FIFOTYPE, ""),
                   ("model/lib/absolute.so", tarfile.SYMTYPE, str(self.model / "lib/model.so.1")),
                   ("model/lib/escape.so", tarfile.SYMTYPE, "../../../escaped"),
                   ("model/lib/broken.so", tarfile.SYMTYPE, "missing.so"),
                   ("model/lib/loop.so", tarfile.SYMTYPE, "loop.so"),
                   ("model/linked", tarfile.SYMTYPE, "lib")]
        (self.model / "lib/model.so").unlink()
        (self.model / "lib/model.so").symlink_to("model.so.1")
        for index, (name, kind, link) in enumerate(attacks):
            with self.subTest(member=name):
                archive = self.root / (str(index) + ".tar.gz")
                with tarfile.open(archive, "w:gz") as stream:
                    stream.add(self.model, arcname="model")
                    member = tarfile.TarInfo(name)
                    member.type = kind
                    member.linkname = link
                    member.size = 1 if kind == tarfile.REGTYPE else 0
                    stream.addfile(member, io.BytesIO(b"x") if member.size else None)
                    if name == "model/linked":
                        child = tarfile.TarInfo("model/linked/child")
                        child.size = 1
                        stream.addfile(child, io.BytesIO(b"x"))
                with self.assertRaises(ValueError), transfer.plugin_source(archive):
                    pass
                self.assertFalse(outside.exists())

    def test_malformed_descriptor_and_unlisted_payload_are_rejected(self):
        result = transfer.export_plugins(self.prefix, {"ocean": self.model_spec})
        archive = Path(result["directory"]) / result["packages"][0]["path"]
        with transfer.plugin_source(archive) as (payload, description):
            root = self.root / "edited"
            shutil.copytree(payload, root / "payload", symlinks=True)
            manager.write_json(root / "plugin.json", description)
        (root / "payload/undeclared").write_text("未登记正文")
        with self.assertRaisesRegex(ValueError, "文件清单"), transfer.plugin_source(root):
            pass
        (root / "payload/undeclared").unlink()
        description["format_version"] = 99
        manager.write_json(root / "plugin.json", description)
        with self.assertRaisesRegex(ValueError, "描述版本"), transfer.plugin_source(root):
            pass

    def test_export_manifest_refuses_escape_missing_and_duplicate_sources(self):
        result = transfer.export_plugins(self.prefix, {"ocean": self.model_spec})
        directory = Path(result["directory"])
        original = result["packages"][0]
        for packages in ([{**original, "path": "../outside.tar.gz"}], [original, original],
                         [{**original, "path": "missing.tar.gz"}]):
            with self.subTest(packages=packages):
                manager.write_json(directory / "export_result.json", {"packages": packages})
                with self.assertRaises(ValueError):
                    transfer.import_sources(directory)

    def test_import_source_discovery_is_direct_sorted_and_ignores_partial_archives(self):
        directory = self.root / "collection"
        directory.mkdir()
        for name in ("b.tar.gz", "a.tgz", ".incomplete.tar.gz", "notes.txt"):
            (directory / name).write_bytes(b"placeholder")
        (directory / "nested/deeper").mkdir(parents=True)
        (directory / "nested/deeper/ignored.tar.gz").write_bytes(b"nested")
        self.assertEqual([path.name for path in transfer.import_sources(directory)], ["a.tgz", "b.tar.gz"])
        broken = self.root / "corrupt.tar.gz"
        broken.write_bytes(b"not a tar archive")
        with self.assertRaises(ValueError), transfer.plugin_source(broken):
            pass


class PluginImportContractTest(unittest.TestCase):
    package = fixtures.ComponentContractTest.package
    configuration = fixtures.ModelImportContractTest.configuration
    describe = fixtures.ModelImportContractTest.describe
    inspect = fixtures.ModelImportContractTest.inspect

    def setUp(self):
        fixtures.ModelImportContractTest.setUp(self)
        self.metadata["model_version"] = "V1.5"
        (self.source / "model_info.json").write_text(json.dumps(self.metadata))
        self.base = self.metadata["name"].lower() + "_propogation"


    def test_old_acoustic_archive_is_rejected_without_native_calls_or_installation_changes(self):
        executable = "plugins/acoustic/bin/dcp_plugin_acoustic"
        program = b"#!/bin/sh\necho should-not-run\n"
        descriptor = {"format_version": 1, "type": "acoustic", "plugin_id": "dcp.acoustic",
                      "version": "1.6.1", "source_instance_name": "source_sound",
                      "compatibility": COMPATIBILITY, "plugin_executable": executable,
                      "plugin_package": "plugins/acoustic",
                      "config_root": "plugins/acoustic/conf",
                      "files": [{"path": executable, "mode": 0o755}]}
        archive = self.root / "old-acoustic.tar.gz"
        with tarfile.open(archive, "w:gz") as stream:
            data = json.dumps(descriptor).encode("utf-8")
            metadata = tarfile.TarInfo("plugin.json")
            metadata.size = len(data)
            stream.addfile(metadata, io.BytesIO(data))
            binary = tarfile.TarInfo("payload/" + executable)
            binary.size = len(program)
            binary.mode = 0o755
            stream.addfile(binary, io.BytesIO(program))
        stale = self.prefix / "plugins/acoustic/conf/preserved.yaml"
        manager.write_json(stale, {"instance_name": "preserved", "endpoint": "127.0.0.1:8730"})
        state = manager.load_state(self.prefix)
        state.update(removed_components=["acoustic"], enabled_instances=["preserved"])
        manager.save_state(self.prefix, state)
        with manager.lifecycle_lock(self.prefix):
            manager.recover_files(self.prefix)
        def snapshot():
            values = {}
            for path in self.prefix.rglob("*"):
                name = path.relative_to(self.prefix).as_posix()
                if path.is_symlink():
                    values[name] = ("link", os.readlink(path))
                elif path.is_file():
                    values[name] = ("file", path.read_bytes())
                else:
                    values[name] = ("directory", None)
            return values
        original = snapshot()
        with self.inspect() as native, self.assertRaisesRegex(ValueError, "仅支持 Model.*acoustic"):
            model_import.import_plugin(self.prefix, archive)
        native.assert_not_called()
        self.verifier.assert_not_called()
        self.assertEqual(snapshot(), original)
        with self.assertRaisesRegex(ValueError, "仅支持 Model.*acoustic"), transfer.plugin_source(archive):
            pass

    def test_removed_acoustic_configuration_does_not_block_model_import(self):
        stale = self.prefix / "plugins/acoustic/conf/removed_sound.yaml"
        manager.write_json(stale, {"instance_name": "removed_sound", "endpoint": "127.0.0.1:8730"})
        original = stale.read_bytes()
        state = manager.load_state(self.prefix)
        state["removed_components"] = ["acoustic"]
        manager.save_state(self.prefix, state)
        with self.inspect() as native:
            result = model_import.import_plugin(self.prefix, self.source)
        self.assertEqual(result["instance_name"], self.base)
        self.assertEqual(stale.read_bytes(), original)
        self.assertFalse(any("--config=" + str(stale) in call.args[0] for call in native.call_args_list))

    def test_same_type_broken_configuration_blocks_import_and_other_type_name_is_not_overwritten(self):
        broken = self.prefix / "plugins/model/conf/broken.yaml"
        broken.parent.mkdir(parents=True, exist_ok=True)
        broken.write_text("损坏的已有模型配置")
        def inspect(command, **kwargs):
            if "--config=" + str(broken) in command:
                raise subprocess.CalledProcessError(1, command, stderr="旧配置损坏")
            return self.describe(command, **kwargs)
        with mock.patch.object(manager.subprocess, "check_output", side_effect=inspect):
            with self.assertRaisesRegex(ValueError, "broken.yaml"):
                model_import.import_plugin(self.prefix, self.source)
        self.assertFalse((self.prefix / "plugins/model/models" / self.base).exists())
        broken.unlink()
        opposite = self.prefix / "plugins/acoustic/conf" / (self.base + ".yaml")
        manager.write_json(opposite, {"instance_name": self.base, "endpoint": "127.0.0.1:8730"})
        original = opposite.read_bytes()
        with self.inspect():
            result = model_import.import_plugin(self.prefix, self.source)
        self.assertEqual(result["instance_name"], self.base + "_01")
        self.assertEqual(opposite.read_bytes(), original)
        self.assertFalse((self.prefix / "plugins/model/conf" / (self.base + ".yaml")).exists())


    def compete_for_last_slot(self, actions):
        gate = threading.Barrier(2, timeout=5)
        reached = threading.local()
        def verify_once(*arguments, **keywords):
            if not getattr(reached, "verified", False):
                reached.verified = True
                gate.wait()
        def execute(action):
            deadline = time.monotonic() + 10
            while True:
                try:
                    return "added", action()
                except BlockingIOError as error:
                    if error.errno not in {errno.EAGAIN, errno.EWOULDBLOCK} or time.monotonic() >= deadline:
                        raise
                    time.sleep(0.005)
                except ValueError as error:
                    return "rejected", str(error)
        self.verifier.side_effect = verify_once
        try:
            with ThreadPoolExecutor(max_workers=2) as workers:
                pending = [workers.submit(execute, action) for action in actions]
                results = [future.result(timeout=15) for future in pending]
        finally:
            self.verifier.side_effect = None
        self.assertEqual(sum(status == "added" for status, _ in results), 1, results)
        rejected = [message for status, message in results if status == "rejected"]
        self.assertEqual(len(rejected), 1, results)
        self.assertIn("16", rejected[0])
        return results

    def test_two_concurrent_imports_cannot_both_claim_the_sixteenth_instance(self):
        with self.inspect():
            for _ in range(15):
                model_import.import_plugin(self.prefix, self.source, {"allow_duplicate": True})
            self.compete_for_last_slot([
                lambda: model_import.import_plugin(self.prefix, self.source, {"allow_duplicate": True}),
                lambda: model_import.import_plugin(self.prefix, self.source, {"allow_duplicate": True})])
        configs = sorted((self.prefix / "plugins/model/conf").glob("*.yaml"))
        expected = {self.base, *[self.base + f"_{index:02}" for index in range(1, 16)]}
        self.assertEqual({path.stem for path in configs}, expected)
        self.assertEqual({path.name for path in (self.prefix / "plugins/model/models").iterdir()}, expected)
        ports = [self.configuration(path.stem)["endpoint"] for path in configs]
        self.assertEqual(len(set(ports)), 16)
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], [])

    def test_scan_and_import_compete_for_one_remaining_instance_without_half_publication(self):
        with self.inspect():
            for _ in range(15):
                model_import.import_plugin(self.prefix, self.source, {"allow_duplicate": True})
            configs = self.prefix / "plugins/model/conf"
            original = {path.stem for path in configs.glob("*.yaml")}
            candidate = self.prefix / "plugins/model/models/discovered_model"
            shutil.copytree(self.source, candidate)
            manifest = manager.manifests(self.prefix)["model"]
            self.compete_for_last_slot([
                lambda: model_import.import_plugin(self.prefix, self.source, {"allow_duplicate": True}),
                lambda: model_import.configure_discovered_model(self.prefix, candidate, manifest)])
        final = {path.stem for path in configs.glob("*.yaml")}
        self.assertEqual(len(final), 16)
        self.assertEqual(len(final - original), 1)
        self.assertTrue(final - original <= {self.base + "_15", "discovered_model"})
        self.assertEqual((candidate / "model_info.json").read_bytes(), (self.source / "model_info.json").read_bytes())
        self.assertEqual(("discovered_model" in manager.load_state(self.prefix)["enabled_instances"]),
                         (configs / "discovered_model.yaml").exists())
        self.assertEqual((self.prefix / "plugins/model/models" / (self.base + "_15")).exists(),
                         (configs / (self.base + "_15.yaml")).exists())
        self.assertEqual(list((self.prefix / "plugins/model/models").glob(".import-*")), [])
        self.assertEqual(list(configs.glob(".discover-*")), [])

    def test_automatic_name_confirmation_and_numbered_instances_preserve_original(self):
        original = (self.source / "model_info.json").read_bytes()
        with self.inspect():
            first = model_import.import_plugin(self.prefix, self.source)
            confirmation = model_import.import_plugin(self.prefix, self.source)
            repeated = model_import.import_plugin(self.prefix, self.source, {"allow_duplicate": True})
        self.assertEqual(first["status"], "imported")
        self.assertEqual(first["instance_name"], self.base)
        self.assertEqual(confirmation["status"], "confirmation_required")
        self.assertEqual(confirmation["instances"], [self.base])
        self.assertEqual(repeated["instance_name"], self.base + "_01")
        first_config = self.configuration(self.base)
        second_config = self.configuration(self.base + "_01")
        self.assertNotEqual(first_config["endpoint"], second_config["endpoint"])
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], [])
        self.assertEqual((self.source / "model_info.json").read_bytes(), original)

    def test_sixteen_instances_include_base_and_reject_seventeenth(self):
        with self.inspect():
            names = [model_import.import_plugin(self.prefix, self.source, {"allow_duplicate": True})["instance_name"]
                     for _ in range(16)]
            with self.assertRaisesRegex(ValueError, "16"):
                model_import.import_plugin(self.prefix, self.source, {"allow_duplicate": True})
        self.assertEqual(names, [self.base, *[self.base + f"_{index:02}" for index in range(1, 16)]])
        self.assertEqual(len(list((self.prefix / "plugins/model/conf").glob("*.yaml"))), 16)
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], [])

    def test_legacy_alias_counts_toward_limit_and_disabled_instances_are_not_ignored(self):
        with self.inspect():
            model_import.import_model(self.prefix, self.source, "legacy_alias")
            result = model_import.import_plugin(self.prefix, self.source)
            self.assertEqual(result["status"], "confirmation_required")
            self.assertEqual(result["instances"], ["legacy_alias"])
            for _ in range(15):
                model_import.import_plugin(self.prefix, self.source, {"allow_duplicate": True})
            with self.assertRaisesRegex(ValueError, "16"):
                model_import.import_plugin(self.prefix, self.source, {"allow_duplicate": True})


    def test_reused_name_does_not_inherit_a_stale_enabled_intent(self):
        state = manager.load_state(self.prefix)
        state["enabled_instances"] = ["other_instance", self.base]
        manager.save_state(self.prefix, state)
        with self.inspect():
            result = model_import.import_plugin(self.prefix, self.source)
        self.assertEqual(result["instance_name"], self.base)
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], ["other_instance"])

    def test_export_import_round_trip_recomputes_name_and_deployment(self):
        metadata = (self.source / "model_info.json").read_bytes()
        spec = {"type": "model", "program": self.prefix / "plugins/model/bin/dcp_plugin_model",
                "model_dir": self.source,
                "description": {**self.description, "runtime_compatibility": COMPATIBILITY}}
        result = transfer.export_plugins(self.prefix, {"source_alias": spec})
        archive = Path(result["directory"]) / result["packages"][0]["path"]
        source_prefix = self.prefix
        self.prefix = self.root / "target"
        self.prefix.mkdir()
        manager.install(self.package("model", "target"), self.prefix)
        before = (self.prefix / "data/db/plugin.db").read_bytes()
        with self.inspect():
            imported = model_import.import_plugin(self.prefix, archive, offline=True)
        self.assertEqual(imported["instance_name"], self.base)
        self.assertEqual((self.prefix / "plugins/model/models" / self.base / "model_info.json").read_bytes(), metadata)
        self.assertEqual((self.prefix / "data/db/plugin.db").read_bytes(), before)
        self.assertEqual(manager.load_state(self.prefix)["enabled_instances"], [])
        self.assertTrue(Path(result["directory"]).is_relative_to(source_prefix))



if __name__ == "__main__":
    unittest.main()
