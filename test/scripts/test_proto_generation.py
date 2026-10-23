#!/usr/bin/env python3
"""Proto 生成入口的重复登记、显式依赖与跨目录 import 合同。"""

import json
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]


class ProtoGenerationTest(unittest.TestCase):
    def configure(self, directory, calls):
        directory = Path(directory)
        (directory / "first.proto").write_text('syntax = "proto3";\n', encoding="utf-8")
        (directory / "second.proto").write_text('syntax = "proto3";\n', encoding="utf-8")
        fixture = '''cmake_minimum_required(VERSION 3.16)
project(ProtoFixture NONE)
include("%s")
set(DCP_PROTOC_EXECUTABLE "${CMAKE_CURRENT_SOURCE_DIR}/protoc-fixture.py")
%s
''' % ((ROOT / "cmake/DcpProto.cmake").as_posix(), calls)
        (directory / "CMakeLists.txt").write_text(fixture, encoding="utf-8")
        return subprocess.run(["cmake", "-G", "Ninja", "-S", str(directory), "-B", str(directory / "build")],
                              capture_output=True, text=True, timeout=30)

    def test_duplicate_file_and_output_name_are_rejected(self):
        cases = [
            'dcp_compile_proto(first "${CMAKE_CURRENT_SOURCE_DIR}/first.proto")\n'
            'dcp_compile_proto(other "${CMAKE_CURRENT_SOURCE_DIR}/first.proto")',
            'dcp_compile_proto(first "${CMAKE_CURRENT_SOURCE_DIR}/first.proto")\n'
            'dcp_compile_proto(first "${CMAKE_CURRENT_SOURCE_DIR}/second.proto")',
        ]
        for calls in cases:
            with self.subTest(calls=calls), tempfile.TemporaryDirectory() as directory:
                result = self.configure(directory, calls)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Proto 重复生成", result.stdout + result.stderr)

    def test_unnamed_dependencies_cannot_be_silently_ignored(self):
        with tempfile.TemporaryDirectory() as directory:
            result = self.configure(directory,
                'dcp_compile_proto(first "${CMAKE_CURRENT_SOURCE_DIR}/first.proto" '
                '"${CMAKE_CURRENT_SOURCE_DIR}/second.proto")')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("DEPENDS", result.stdout + result.stderr)

    def test_same_template_cannot_be_generated_under_two_output_names(self):
        with tempfile.TemporaryDirectory() as directory:
            (Path(directory) / "first.proto.in").write_text(
                'syntax = "proto3";\npackage dcp.test.v@DCP_RPC_VERSION@;\n', encoding="utf-8")
            result = self.configure(directory,
                'dcp_compile_proto(first "${CMAKE_CURRENT_SOURCE_DIR}/first.proto")\n'
                'dcp_compile_proto(other "${CMAKE_CURRENT_SOURCE_DIR}/first.proto")')
            self.assertNotEqual(result.returncode, 0)
            self.assertIn("Proto 重复生成", result.stdout + result.stderr)

    def test_cross_directory_import_and_dependency_rebuild(self):
        with tempfile.TemporaryDirectory() as directory:
            directory = Path(directory)
            imports = directory / "shared contracts"
            imports.mkdir()
            dependency = imports / "common.proto"
            dependency.write_text('syntax = "proto3";\n', encoding="utf-8")
            fixture = directory / "protoc-fixture.py"
            fixture.write_text('''#!/usr/bin/env python3
import json
from pathlib import Path
import sys
arguments = sys.argv[1:]
output = Path(arguments[arguments.index("--cpp_out") + 1])
(output / "arguments.json").write_text(json.dumps(arguments))
(output / "first.pb.cc").write_text("")
(output / "first.pb.h").write_text("")
''', encoding="utf-8")
            fixture.chmod(0o755)
            result = self.configure(directory, '''dcp_compile_proto(first "${CMAKE_CURRENT_SOURCE_DIR}/first.proto"
    IMPORT_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/shared contracts"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/shared contracts/common.proto")
add_custom_target(generate ALL DEPENDS ${DCP_first_PROTO_SRCS})''')
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            build = directory / "build"
            subprocess.run(["cmake", "--build", str(build)], check=True, capture_output=True, timeout=30)
            arguments = json.loads((build / "arguments.json").read_text())
            self.assertIn("-I" + str(imports), arguments)
            (build / "arguments.json").unlink()
            dependency.write_text('syntax = "proto3";\n// 已变化\n', encoding="utf-8")
            subprocess.run(["cmake", "--build", str(build)], check=True, capture_output=True, timeout=30)
            self.assertTrue((build / "arguments.json").exists(), "import 依赖变化必须触发重新生成")


if __name__ == "__main__":
    unittest.main()
