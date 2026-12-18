# PriSM-S2

PriSM-S2 是一个双端隐私保护空间覆盖判定的 C++ 研究原型。它在固定网格区域上计算查询区域的面积覆盖界，由查询方获知判定结果，并仅在接受时通过 OT 接收响应方载荷。真实密码实现采用半诚实模型，未经过独立安全审计。

本仓库提供实现、构建脚本和测试代码，不包含数据集、历史实验结果、日志或构建产物。

## 构建与测试

已使用 Ubuntu 22.04、GCC 11、CMake 3.22、Python 3 和 libsodium 1.0.18 验证。几何与模拟对照使用 C++17，密码适配层使用 C++20。构建前请准备 `pkg-config`、libsodium 开发文件，以及启用 SimplestOT、SoftSpokenOT 和 coproto Boost 支持的 libOTe 2.2 安装（不能启用 mock base OT）。CMake 默认搜索 `$HOME/libOTe/out/install/linux`；如安装在其他位置，配置时传入 `-DPRISM_LIBOTE_PREFIX=...`。CMake 不会自动下载依赖。

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
ctest --test-dir build --output-on-failure
./build/prism_s2_experiment --scenario multi_round --rho 0.8 --max-depth 4
```

上述测试使用合成夹具，无需下载数据集。`prism_s2_experiment` 启动独立的 Q/R 进程，使用真实密码学组件；`prism_s2_oracle` 是独立的模拟对照，不提供密码学安全性。

## 可选：真实 S2 数据集路径

在 Ubuntu 22.04 x86-64 上准备 OpenSSL 开发文件与 Abseil 运行库。按照 `scripts/build_local_s2.sh` 的提示，将 Google S2 Geometry 0.10.0 源码归档和匹配的 Abseil 开发包放到 `third_party/downloads/`。运行脚本后重新配置和编译，即可生成 `prism_s2_geography`：

```bash
bash scripts/build_local_s2.sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
```

如需运行数据集实验，请自行获取 `graph_sensor_locations.csv` 和 `metr-la.csv`，把它们放在仓库根目录，再运行 `python3 scripts/run_dataset_experiment.py`。默认输出到 `experiment_results/metr_la_s2/`。补充实验脚本依赖先前生成的历史基线；没有基线时，默认 CTest 不注册该测试。

## 代码与许可

- `include/` 和 `src/`：协议接口、几何逻辑、密码组件与命令行入口。
- `tests/` 和 `scripts/`：回归测试、合成夹具、实验运行和分析脚本。
- `third_party/volepsi/`：编译所需的最小 Paxos OKVS 头文件及原始 MIT 许可证。其他依赖见 [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)。

PriSM-S2 自有代码采用 [Apache License 2.0](LICENSE)（SPDX：`Apache-2.0`）。第三方源码仍适用其各自的许可证。

**专利授权：** 按照 Apache License 2.0 第 3 条，每位贡献者授予全球性、非独占、免版税的专利许可，仅涵盖其有权许可、且由其贡献单独使用或与该贡献所提交到的作品结合时必然被侵犯的专利权利要求。若被许可方就本作品或其中的贡献提起第 3 条所述的专利侵权诉讼，根据本许可证授予该方的本作品专利许可自起诉之日起终止。完整条款以 [LICENSE](LICENSE) 原文为准。