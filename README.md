# ChampSim Frontend Research Snapshot

现有解耦前端、Jcache 和理想 top-2 路径模型的可复用源码快照，供独立前端工作继续开发。
模拟器基于 ChampSim `5f0be14a12f81baec35583dd4721afa654e93981`；保留上游源码、测试和许可证。
当前实验假设见 [simulator/FRONTEND.md](simulator/FRONTEND.md)，完整建模规范见
[docs/technical_route.md](docs/technical_route.md)，实施过程见
[docs/implementation_history.md](docs/implementation_history.md)，接手入口见
[docs/handoff.md](docs/handoff.md)。

## 目录

| 路径 | 内容 |
|---|---|
| `simulator/` | 修改后的 ChampSim、前端模型、预测器、配置与 C++ 测试 |
| `scripts/`、`slurm/` | trace 元数据转换、运行器、Slurm 提交与汇总 |
| `data/frontend_trace/` | 统一后的 574 点共享 trace 索引、路径映射及权限验证 |
| `data/spec26/` | 422 个已有 SimPoint 的完整路径索引、权重、寄存器映射与仿真参数 |
| `experiments/scopes/` | 冻结的 3 点诊断集、60 点主实验集 |
| `experiments/reference_w16/` | 最近 3 点 × 3 策略的结果、命令与溯源收据 |
| `tools/`、`tests/` | C++ 离线供指 / top-2 profiling 工具及回归测试 |
| `docs/technical_route.md` | 完整前端、Jcache、2-path 建模规范和统计口径 |
| `docs/implementation_history.md` | 从离线分析到解耦前端和 Jcache 的实施过程 |

## 构建

需要 GCC 11+、Python 3.9+、Git、make、gzip/xz；ChampSim 依赖由固定版本 vcpkg 提供。

```bash
git clone --recurse-submodules https://github.com/MrAI-Arch/champsim-frontend.git
cd champsim-frontend
cd simulator
vcpkg/bootstrap-vcpkg.sh -disableMetrics
VCPKG_MAX_CONCURRENCY=1 vcpkg/vcpkg install --disable-metrics
./config.sh champsim_config.json
make -j2
```

标准 16-wide 二进制为 `simulator/bin/frontend_w16`。
复现最近诊断实验时，改用 `./config.sh config/frontend/w16_pure_fe.json`，
再 `make -j2`，生成 `bin/frontend_w16_pure_fe`。这是显式放宽下游资源的诊断配置，
并且使用 1 MiB、1-cycle L1I；标准配置是 32 KiB、4-cycle L1I。
大型依赖安装或构建按 [AGENTS.md](AGENTS.md) 提交 Slurm。

## SPEC2026 与已有 trace

```text
SPEC 原始运行树： /scratch/workloads/frontend_trace/spec_cpu2026/spec/
固定数据集：      /scratch/workloads/frontend_trace/spec_cpu2026/dataset_422/
原始 manifest：  /scratch/workloads/frontend_trace/spec_cpu2026/dataset_422/manifest.json
```

8 个 benchmark、37 条命令、422 个点；逐点信息在
[data/spec26/README.md](data/spec26/README.md)。Git 中保存路径和小型元数据；
约 414.6 GB ChampSim trace、320.5 GB PT trace 和逐点反汇编通过上述集群路径访问。
在另一台机器使用时，复制已有数据集后设置 `SPEC26_DATASET`：

```bash
export SPEC26_DATASET=/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422
python3 scripts/check_dataset.py
python3 scripts/check_dataset.py --point 723.llvm_r.cmd01/cluster03.i000263
```

## 运行

先用短样本验证集群数据和二进制连接：

```bash
point="$SPEC26_DATASET/points/723.llvm_r.cmd01/cluster03.i000263"
python3 scripts/prepare_simulator_code.py \
  "$point/cluster03.i000263.disasm.tsv" results/smoke/code.tsv
simulator/bin/frontend_w16 --decoupled --code-map results/smoke/code.tsv \
  --no-repeat --warmup-instructions 10000 --simulation-instructions 100000 \
  --json results/smoke/stats.json "$point/cluster03.i000263.champsimtrace.gz"
```

完整 ROI 每任务 1 CPU、8 GiB，提交 `cpu-scavenger`，以下为 3 点 × 3 策略：

```bash
python3 scripts/submit_simulator_2path_upper.py \
  --scope experiments/scopes/diagnostic_3.json \
  --binary simulator/bin/frontend_w16_pure_fe \
  --output results/new_frontend_diagnostic \
  --include-baseline --ideal-backend --frontend-profile downstream_relaxed \
  --fetch-blocks 16
```

保留每个实验的独立输出目录。`main_60.json` 是原有 60 点集；
并行数组不设 `%N` 限流。逐点 warmup/ROI 必须使用 `simulation_parameters.json`，
通常为 100M warmup + 99.9M ROI；少数早期点 warmup 为 0。

## 验证与建模口径

```bash
make test
make smoke
cd simulator
make pytest
make -j2 test OBJ_ROOT=.cstest_snapshot DEP_ROOT=.cstest_snapshot \
  CPPFLAGS=-I.csconfig TEST_CXXFLAGS="-g0 -O0"
```

当前 `--decoupled` 路径在 `src/main.cc` 强制方向 oracle；BTB、间接目标和 RAS 仍建模。
FDIP 发出真实缓存请求，未开启 `--perfect-icache`。
`--ideal-backend` 仅绕过数据访存延迟；`--two-path --jcache-unbounded` 是 trace 验证候选的
理想路径选择上界，尚未模拟两个后端上下文同时执行。
详细假设和计数器局限请先读 [simulator/FRONTEND.md](simulator/FRONTEND.md)。

旧离线流程保存在 [docs/offline_workflow.md](docs/offline_workflow.md)。

Current shared data paths: see [trace relocation notes](docs/trace_locations.md).
