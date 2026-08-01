# DCP V1.2 整改进度

> 当前唯一执行计划：`docs/remediation/v1.2/plan.md`

| Phase | Status | Start HEAD | End HEAD | Debug | Release | Scope | Tree | Notes |
|---|---|---|---|---|---|---|---|---|
| F00 | ACCEPTED | 0c750a0a8df9c8c832294c0e595e83dd1dfc5085 | f2958cc2b0ddf6f246a44211d78dc1fd7130df87 | 55/56 | 55/56 | PASS | PASS | dcp_scripts_package_install_test FAIL（F11 新增 release-notes 后修复）；checker 修复中文路径引号 |
| F01 | ACCEPTED | ffc22d39fa3ce9b79767a62cbcdb5ca114757bd5 | 518c36439c14446e894bb4e6a9d672eaffb69835 | 59/60 | 59/60 | PASS | PASS | dcp_scripts_package_install_test FAIL（同 F00，F11 修复） |
| F02 | ACCEPTED | c92d2de325b5c64010011f9a6f14da55d95e0c33 | 6a4ad97db90eea4449981278709fabb63ac1f6e0 | 59/60 | 59/60 | PASS | PASS | dcp_scripts_package_install_test FAIL（同 F00，F11 修复） |
| F03 | ACCEPTED | ccf6e71090582dec71ebbddbb6ea70e7b539044c | 1b6f0d3f91ef62a70adcd790dd28f8438e181e46 | 57/58 | 57/58 | PASS | PASS | dcp_scripts_package_install_test FAIL（同 F00，F11 修复）；scope checker 修复 MOVE+MODIFY rename 检测 |
| F04 | ACCEPTED | 2c092c93039c580ebaf4e76f1b04a776c129548d | 20deb8a4d8f9b896a81f3229284adee7e54e9e51 | 49/53 | - | PASS | PASS | 3 个预存环境失败 + 1 个已知 flaky；scope checker 修复 A-for-MODIFY 判定 |
| F05 | ACCEPTED | 9130224523009a1d44a5ec7b36c598d69f1c004a | 4636cdb | 48/51 | - | PASS | - | 3 个预存环境失败；scope checker 修复 M+A 判定 |
| F06 | ACCEPTED | be798cd8fb10b1a71c802af49fbfc7e6983e92de | 28173c3 | 48/51 | - | PASS | - | 3 个预存环境失败 |
| F07 | ACCEPTED | ba4914ebb180d0d03da01e9e79792ebf474d69be | d516e94 | 48/51 | - | PASS | - | 3 个预存环境失败 |
| F08 | ACCEPTED | 364aaabca171a61ac6bc55d3013263893c27509d | 9367f12 | 44/47 | - | PASS | - | 3 个预存环境失败 |
| F09 | ACCEPTED | 90f2edbb6c380aa18504ef8e760f6dbbc39ee0de | ab4bbee | 45/48 | - | PASS | - | 3 个预存环境失败 |
| F10 | ACCEPTED | f211cd4d5d1cb75407ad32f5f81585c2a0780d44 | 51c03da | 48/51 | - | PASS | - | 3 个预存环境失败 |
| F11 | ACCEPTED | 9bc4a971b43d3edf1b005d9d1c0c04ded800da97 | abb6615 | 45/48 | - | PASS | - | 3 个预存环境失败 |
| F12 | ACCEPTED | ee13e40ed4c5f1ec62eb3fbd17ecdb25df8fbb2d | 5041765 | 45/48 | - | PASS | - | 3 个预存环境失败 |

状态只允许：

```text
TODO
DOING
BLOCKED
DONE
ACCEPTED
```

`Start HEAD` 必须在阶段第一笔修改前记录，并保持为该阶段的固定比较起点。
`End HEAD` 记录通过全部验收的实现提交；随后允许用一个只修改本进度文件的验收记录提交将阶段标记为 `ACCEPTED`。
下一阶段的 `Start HEAD` 必须是该验收记录提交的完整 HEAD。
