# 故障演练方案总目录

> **适用团队**：系统运维 / SRE / 基础设施
> **目标系统**：FusionOS 测试服务器（500GB 内存，内核 5.10 分支）
> **总演练时长**：约 6 小时（三场 + 复盘，建议分 3 天进行）

---

## 演练场景一览

| # | 场景名称 | 难度 | 时长 | 核心技能 |
|---|----------|------|------|----------|
| 1 | [D-Bus 级联故障](dbus_fault_drill_plan.md) | ⭐⭐⭐⭐ | 30-60 min | systemd 服务依赖、/etc/passwd 修复、用户管理 |
| 2 | [内存泄漏 + Kernel Panic 复合故障](drill2_oom_panic_plan.md) | ⭐⭐⭐⭐⭐ | 60-120 min | OOM 分析、vmcore/crash 分析、内核模块排查 |
| 3 | [存储层静默数据损坏](drill3_storage_corrupt_plan.md) | ⭐⭐⭐⭐⭐⭐ | 90-150 min | dm-flakey、kprobe hook、块设备层调试、数据完整性 |

---

## 建议执行顺序

```
场景 1（D-Bus 级联故障）──  热身，建立排查信心
         │
         ▼
场景 2（OOM + Kernel Panic）── 进阶，考验深层功底
         │
         ▼
场景 3（存储层静默损坏）── 高级，多层独立故障 + 数据完整性
         │
         ▼
     综合复盘 ── 对比三场故障，总结方法论
```

> **建议**：每场演练间隔 1-2 天，让参与者有时间消化前一场的经验。场景 3 建议安排在场景 1、2 之后一个月，作为高级考核。

---

## 技能矩阵

| 技能领域 | 场景 1 | 场景 2 | 场景 3 |
|----------|:------:|:------:|:------:|
| systemd 服务排查 | ✅ 核心 | - | - |
| /etc/passwd 修复 | ✅ 核心 | - | - |
| journalctl 日志分析 | ✅ | ✅ | ✅ |
| OOM Killer 分析 | - | ✅ 核心 | - |
| vmcore/crash 分析 | - | ✅ 核心 | - |
| 内核模块排查 | - | ✅ 核心 | ✅ 核心 |
| slab 内存分析 | - | ✅ | - |
| 根因 vs 表象区分 | ✅ | ✅ 核心 | ✅ 核心 |
| device-mapper 调试 | - | - | ✅ 核心 |
| kprobe/ftrace 分析 | - | - | ✅ 核心 |
| 数据完整性校验 | - | - | ✅ 核心 |
| 多层独立故障排查 | - | - | ✅ 核心 |

---

## 文件清单

### 场景 1：D-Bus 级联故障

| 文件 | 路径 | 说明 |
|------|------|------|
| 演练文档 | [dbus_fault_drill_plan.md](dbus_fault_drill_plan.md) | 含注入脚本、评分标准、提示卡 |

> 场景 1 的注入脚本直接内嵌在文档中，无需额外源码文件。

### 场景 2：内存泄漏 + Kernel Panic

| 文件 | 路径 | 说明 |
|------|------|------|
| 演练文档 | [drill2_oom_panic_plan.md](drill2_oom_panic_plan.md) | 主文档 |
| 泄漏程序 | [mem_leak_service.c](mem_leak_service.c) | 用户态内存泄漏 |
| 内核模块 | [hwmon_collector.c](hwmon_collector.c) | slab 泄漏 + 空指针 |
| 编译文件 | [Makefile](Makefile) | 内核模块编译 |
| 注入脚本 | [inject_fault.sh](inject_fault.sh) | 一键注入（支持 --fast） |

### 场景 3：存储层静默数据损坏

| 文件 | 路径 | 说明 |
|------|------|------|
| 演练文档 | [drill3_storage_corrupt_plan.md](drill3_storage_corrupt_plan.md) | 主文档 |
| 内核模块 | [bio_corruptor_mod/bio_corruptor.c](bio_corruptor_mod/bio_corruptor.c) | kprobe 拦截 submit_bio |
| 模块编译 | [bio_corruptor_mod/Makefile](bio_corruptor_mod/Makefile) | 内核模块编译 |
| 篡改服务 | [data_tamper.c](data_tamper.c) | 伪装为 integrity-checker |
| 注入脚本 | [inject_storage_fault.sh](inject_storage_fault.sh) | dm-flakey + 模块 + 服务 |

---

## 评分体系对比

| 项目 | 场景 1 | 场景 2 | 场景 3 |
|------|--------|--------|--------|
| 满分 | 60 分 | 100 分 | 120 分 |
| 🏆 优秀线 | ≥50 | ≥85 | ≥100 |
| ✅ 合格线 | ≥35 | ≥50 | ≥60 |
| 提示卡数量 | 3 级 | 4 级 | 5 级 |

---

## 通用注意事项

> [!WARNING]
> 1. **必须打快照**：三场演练都会导致系统异常，必须提前打 VM 快照
> 2. **确保带外访问**：场景 1 SSH 会断，场景 2 系统会宕机，场景 3 数据持续损坏，需要 IPMI/控制台
> 3. **FusionOS 适配**：每个文档末尾都有 FusionOS 与 Ubuntu 的差异对照表
> 4. **场景 2 特别注意**：必须先配好 `kdump` + `panic_on_oops=1`，否则无 vmcore
> 5. **场景 3 特别注意**：需要 `dm-flakey` 内核模块支持（`modprobe dm-flakey`），且使用回环设备隔离，不影响根文件系统
