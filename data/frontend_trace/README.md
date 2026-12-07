# Frontend Trace Collection

统一的前端研究 trace 数据区，根目录为 `/scratch/workloads/frontend_trace/`。
SPEC2026 与 PostgreSQL 数据均为物理移动，原目录 `/scratch/workloads/spec26`
和 `/scratch/workloads/BTB` 已撤销，没有设置兼容软链接。

## 目录与入口

| 目录 | 内容与推荐入口 |
|---|---|
| `spec_cpu2026/dataset_422/` | 8 个 SPEC CPU2026 程序、37 条命令、422 个验证过的 SimPoint |
| `postgresql_benchbase/` | 6 个 BenchBase/PostgreSQL 负载、48 次执行、152 个验证过的 SimPoint |
| `btb_experiments/spec26_fdip8k/` | 原 SPEC2026 FDIP/8K BTB 实验及结果 |
| `btb_experiments/spec26_lioncove_422/` | 原 SPEC2026 Lion Cove BTB 实验及结果 |
| `btb_experiments/postgresql_lioncove_152/` | 原 PostgreSQL 152 点 LRU/OPT BTB 对照及报告 |
| `catalog/trace_paths.tsv` | 574 个当前可用点的统一路径索引 |
| `catalog/VERIFIED.json` | 索引验证和迁移说明 |

`spec_cpu2026/` 还保留原有候选版本、SimPoint/BBV、SPEC 输入/ELF、采集工具和日志。
`postgresql_benchbase/` 保留模板数据库、录制 chunk、严格反汇编、依赖和历史版本。
实验数据不做去重删除；同文件系统移动保留硬链接。

## 使用 trace

优先读取 `catalog/trace_paths.tsv`，每行提供数据集、负载、点号、权重、
warmup/ROI、ChampSim trace、PT trace、反汇编、原始验证收据以及 trace SHA256。
`binary_trace_relative` 相对于本根目录，可用于搬到其他位置后的路径重建。
所有索引文件均为普通文件。

两个数据集也分别有 `trace_paths.current.tsv`：

```text
spec_cpu2026/trace_paths.current.tsv
postgresql_benchbase/trace_paths.current.tsv
```

SPEC2026 通常采用 100M warmup + 99.9M ROI，早期区间 warmup 可为 0；
必须使用逐点 `simulation_parameters.json`，并读取各自 `registers.tsv`。
PostgreSQL 默认 release 是 `warmup_50M`，为 50M warmup + 100M ROI；
`warmup_10M` 仅作为历史版本保留。

```bash
export SPEC26_DATASET=/scratch/workloads/frontend_trace/spec_cpu2026/dataset_422
```

历史 `manifest.json`、`trace_paths.tsv` 和验证收据保留原始字节及采集路径，
其哈希仍可用于核对。当前路径以本根目录下的统一索引为准；
完整旧新路径映射在 `catalog/path_mapping.json`。
采集/实验脚本中的固定目录已更新，内部原有工具链接的目标也已修正。

## 共享读取

所有普通文件向所有用户开放读取权限，目录开放读取与进入权限；
原有可执行文件保留执行权限。请将本目录作为共享只读数据使用，
新的模拟器源码和结果应放在各自的工作目录。

迁移审计、计数与权限检查记录位于 `catalog/migration_audit.json`。
验证覆盖路径、元数据和逐点文件存在性；大体积 trace 的 SHA256 采用
既有全量审计收据，本次没有重复扫描约 TB 级内容。
