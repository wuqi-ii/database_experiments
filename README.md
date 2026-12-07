# database_experiments

数据库实验小组仓库，基于本次导入的 BusTub 教学数据库代码（CMake 项目标记为 2023.1）。用于共享实验代码、测试与协作记录。

当前已完成 P1 缓冲池和 P2 B+ 树索引的实现及本地验证，具体范围见下文和改动记录。

## 小组成员

- 古淞滔
- 刘婧怡
- 文泰龙
- 张峻鸣
- 盛雅雯

## 项目结构

| 路径 | 内容 |
| --- | --- |
| `src/` | 数据库实现与头文件 |
| `test/` | 单元测试与 SQL 测试 |
| `tools/` | Shell、基准测试等工具 |
| `third_party/` | 随项目提供的第三方依赖 |
| `build_support/` | 格式检查、静态检查等辅助工具 |
| `build_project.sh`、`p1_test.sh`、`p2_test.sh` | 原始构建与分阶段测试脚本 |
| [CONTRIBUTING.md](CONTRIBUTING.md) | 团队协作与文档维护规范 |
| [CHANGELOG.md](CHANGELOG.md) | 项目改动记录 |

## 构建与测试

建议在 Linux 或 Windows 的 WSL2 中使用 CMake 3.10 及以上版本、支持 C++17 的编译器和 Make；项目建议使用 Clang 14。原始 Dockerfile 使用 Clang 12，与该建议存在版本差异，使用时请记录实际环境。

在仓库根目录运行：

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j 2

# 示例：单独构建并执行 P1 的三个测试
cmake --build build --target extendible_hash_table_test lru_k_replacer_test buffer_pool_manager_instance_test -j 2
./build/test/extendible_hash_table_test
./build/test/lru_k_replacer_test
./build/test/buffer_pool_manager_instance_test

# 需要检查全部测试时，先构建测试目标
cmake --build build --target build-tests -j 2
ctest --test-dir build --output-on-failure
```

初始代码中的部分功能可能尚未实现，测试结果应以成员实际运行记录为准。构建目录中的原有缓存和二进制不作为测试证据。

在 PowerShell 中进入仓库根目录后，可以使用 WSL Ubuntu 22.04 运行 P1 检查脚本。

```powershell
wsl -d Ubuntu-22.04 -- bash ./p1_test.sh
```

该脚本使用 WSL 中的 CMake、Clang 14、clang-format-14、clang-tidy-14 和 Python 3，自动创建仓库内的 `build/`，构建原有三个 P1 模块测试，执行 P1 范围的格式、lint、静态检查和 CTest。测试程序保存在 `build/test/`，任一步失败时脚本立即停止。后续运行复用 `build/` 中的构建结果。


P1 测试截图显示 29 项测试全部通过，详见 [测试截图](测试截图/project1.png)。

## P2 构建与验证

在 PowerShell 的仓库根目录中先配置构建目录，再运行原脚本。

```powershell
wsl -d Ubuntu-22.04 -- cmake -S . -B build -DCMAKE_C_COMPILER=clang-14 -DCMAKE_CXX_COMPILER=clang++-14 -DCMAKE_BUILD_TYPE=Debug -DCMAKE_EXE_LINKER_FLAGS=-no-pie
wsl -d Ubuntu-22.04 -- bash ./p2_test.sh
```

`p2_test.sh` 保持原样。当前仓库的规模用例实际位于 `b_plus_tree_insert_test.cpp`，名为 `BPlusTreeConcurrentTestC1.ScaleTestC1`。CMake 将同一原有用例导出为脚本要求的 `b_plus_tree_sequential_scale_test` 入口。该入口复用现有测试内容，指导书中缺失的独立测试源码仍未提供。

原有两项删除用例带有 `DISABLED_` 标记，默认执行会跳过。需要核验删除时显式运行原用例。

```powershell
wsl -d Ubuntu-22.04 -- ./build/test/b_plus_tree_delete_test --gtest_also_run_disabled_tests
```

本地验收使用 Clang 14 的 Debug 构建，并开启 AddressSanitizer 和 UndefinedBehaviorSanitizer。原脚本的格式、lint、P2 静态检查和可用测试入口均通过，显式执行的原有删除用例、P1 回归及混合读写扫描诊断也通过。原脚本未设置失败即停，验收时需同时检查各步骤输出。

## 团队协作

成员直接在 `main` 上提交并 push，统一按以下顺序维护：

1. 每次开始修改前，执行 `git pull --ff-only origin main`，获取最新代码和 `CHANGELOG.md`，阅读其他成员的最新记录。
2. 完成修改和相关验证，在最新 CHANGELOG 的“未发布”部分追加自己的记录；涉及使用方式等变化时同步更新 README。
3. 将代码、改动记录和相关文档放在同一次提交中。push 前执行 `git pull --rebase origin main`，同步期间新增的远程提交。
4. 如有冲突，保留双方的有效改动和记录，解决后重新验证，再执行 `git push origin main`。若再次被拒绝，重复同步流程，不强制推送。

完整命令与冲突处理见 [协作指南](CONTRIBUTING.md)。

原工程附带的 `.github/workflows/cmake.yml` 仅监听 `master`，且使用旧版运行环境；本次保留原文件，尚未适配本仓库的 `main`，请按上面的命令执行本地验证。

## README 维护说明

- 修改构建命令、依赖、目录结构、使用方式或协作流程时，由本次改动的提交者在同一次提交 中更新本文件。
- 功能实现细节放在代码注释或专门文档中；README 保留项目入口、构建步骤和协作指引，并检查相对链接是否有效。
- 只有实际验证后才能写“通过”或“已完成”；未执行的检查应标注原因。
- 维护小组成员时只记录姓名，不添加学号、个人联系方式、凭据或本机绝对路径。

## 项目改动记录维护

每次修改前先 pull 最新的 [CHANGELOG.md](CHANGELOG.md)，每次影响功能、修复、测试、依赖、构建或文档的提交，都在“未发布”部分追加记录：日期、作者、改动内容、原因及验证结果。保留其他成员的记录，与本次代码一起 commit 和 push；阶段验收时将相关记录归档到日期条目。填写格式和示例见 [协作指南](CONTRIBUTING.md#改动记录的填写方式)。

## 来源与许可

本仓库代码来源于小组提供的 BusTub 初始工程，上游项目为 [cmu-db/bustub](https://github.com/cmu-db/bustub)。由于原始目录没有 Git 历史，无法确认其对应的上游提交。本次保留原有 [LICENSE](LICENSE) 和第三方依赖中的许可文件；修改及分发时应继续保留这些声明。
