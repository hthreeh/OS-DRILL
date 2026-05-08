# 故障演练 #2：内存泄漏 + Kernel Panic 复合故障

> **场景**：用户态内存泄漏 + 内核态 slab 泄漏 + 空指针解引用，三重故障叠加导致系统宕机
> **难度**：⭐⭐⭐⭐⭐ (高)
> **预计排查时间**：60-120 分钟
> **目标系统**：FusionOS 测试服务器（500GB 内存，内核 5.10 分支）
>
> **500GB 大内存服务器时序参考**：用户态泄漏 128MB/2s ≈ 64MB/s，填满 30%(~144GB) 约 38 分钟，填满 60%(~288GB) 约 77 分钟。`inject_fault.sh` 会自动计算延迟。建议先用 `--fast` 模式调试确认流程无误。

---

## 一、故障设计原理

```
用户态: session-cache-service          内核态: hwmon_collector.ko
        │                                      │
        │ 每2秒 malloc 128MB (不 free)          │ 每1秒 kmalloc 1MB (不 kfree)
        │ 占用用户态物理内存                     │ 占用内核 slab 内存
        ▼                                      ▼
    ┌──────────────────────────────────────────────┐
    │           系统总内存逐渐耗尽 (500GB 服务器)     │
    └──────────────────┬───────────────────────────┘
                       │
           ┌───────────┼───────────┐
           ▼                       ▼
    OOM Killer 出动              内核模块 kmalloc 返回 NULL
    (泄漏进程受 oom_score_adj     但代码未检查返回值
     保护，优先杀其他进程)              │
           │                       ▼
           │               memset(NULL, ...)
           │                       │
           │                       ▼
           │                    Oops (空指针解引用)
           │                       │
           │              ┌────────┴────────┐
           │              │ panic_on_oops=1 │ ← inject_fault.sh 自动设置
           │              └────────┬────────┘
           │                       ▼
           │              ★ Kernel Panic ★
           │                       │
           ▼                       ▼
    系统日志中留下            kdump 捕获 vmcore
    OOM 记录(误导项)         系统宕机后自动重启
```

**复杂度体现**：
1. OOM Killer 先杀用户态进程 → 参与者可能误以为这就是根因
2. 真正的 Panic 来自内核模块 → 需要分析 vmcore 才能定位
3. 内核模块名 `hwmon_collector` 看起来像正常的硬件监控 → 不容易直接怀疑
4. `/proc/hwmon_collector` 显示"采集正常" → 伪装成合法驱动

---

## 二、演练前准备（出题人操作）

### 2.1 安装依赖

```bash
# FusionOS (openEuler系)
sudo dnf install -y gcc make kernel-devel crash kexec-tools

# Ubuntu 系
# sudo apt install -y build-essential linux-headers-$(uname -r) crash kdump-tools
```

### 2.2 设置 panic_on_oops（⚠️ 关键步骤）

> [!CAUTION]
> 空指针解引用默认产生的是 **Oops**，不是 **Panic**。必须设置此参数，否则不会触发 kdump 生成 vmcore！

```bash
# 临时生效
echo 1 > /proc/sys/kernel/panic_on_oops
echo 10 > /proc/sys/kernel/panic   # Panic 后 10 秒自动重启

# 永久生效
echo "kernel.panic_on_oops = 1" >> /etc/sysctl.conf
echo "kernel.panic = 10" >> /etc/sysctl.conf
sysctl -p
```

> 注入脚本 `inject_fault.sh` 会自动设置此参数，手动注入时需自行确认。

### 2.3 配置并启用 kdump

> [!CAUTION]
> **必须先配好 kdump**，否则 Panic 后没有 vmcore 可分析，演练就废了！

```bash
# 1. 检查 kdump 状态
systemctl status kdump

# 2. 如果未启用，配置 crashkernel 参数
# FusionOS/openEuler:
grubby --update-kernel=ALL --args="crashkernel=256M"

# 3. 确认 vmcore 存储路径
cat /etc/kdump.conf | grep "^path"
# 默认: /var/crash/

# 4. 重启使 crashkernel 生效
reboot

# 5. 重启后验证
cat /proc/cmdline | grep crashkernel
systemctl status kdump
```

### 2.4 编译故障组件

```bash
# 创建工作目录
sudo mkdir -p /opt/drill2
# 源代码文件位于仓库根目录，直接拷贝
sudo cp mem_leak_service.c hwmon_collector.c Makefile inject_fault.sh /opt/drill2/
cd /opt/drill2

# 编译用户态泄漏程序（注意：不需要 -lpthread）
gcc -O2 -o session-cache-service mem_leak_service.c

# 编译内核模块
make

# 验证产物
ls -la session-cache-service hwmon_collector.ko

# 验证内核模块兼容性（检查是否能加载）
modinfo ./hwmon_collector.ko
```

### 2.5 打虚拟机快照

```bash
# 在 VMware/KVM 宿主机上打快照（非常重要！）
# VMware: 虚拟机 → 快照 → 拍摄快照 → "drill2_before"
# KVM: virsh snapshot-create-as <vm-name> drill2_before
```

---

## 三、故障注入（出题人操作）

### 3.1 快速注入（使用一键脚本）

```bash
# 标准模式：根据内存大小自动计算延迟
sudo bash /opt/drill2/inject_fault.sh

# 快速模式：10秒后立即加载内核模块（调试用）
sudo bash /opt/drill2/inject_fault.sh --fast
```

> 脚本会自动设置 `panic_on_oops=1`、`oom_score_adj=-1000`（防止泄漏进程被 OOM Killer 提前杀掉），并根据可用内存自动计算内核模块加载延迟时间。支持 Ctrl+C 安全清理。

### 3.2 手动注入（可精确控制节奏）

```bash
# 步骤1: 启动用户态内存泄漏
cd /opt/drill2
nohup ./session-cache-service > /var/log/session-cache-service.log 2>&1 &

# 步骤2: 等内存消耗一段时间后，加载内核模块
# 可用 free -h 观察内存消耗进度
watch -n 5 free -h

# 步骤3: 当空闲内存降到 30% 左右时，加载内核模块加速触发
sudo insmod hwmon_collector.ko collect_interval=1 alloc_size=1048576

# 步骤4: 等待系统自然 Panic（或加速：减小 collect_interval）
```

### 3.3 清理伪装痕迹

```bash
# 删除源码，只留运行中的进程和已加载的模块
rm -rf /opt/drill2/*.c /opt/drill2/Makefile /opt/drill2/*.sh
rm -f /opt/drill2/*.o /opt/drill2/*.mod* /opt/drill2/modules.order /opt/drill2/Module.symvers
history -c
```

---

## 四、故障现象（参与者会看到的）

### 4.1 系统宕机后重启

- 服务器自动重启（kdump 捕获 vmcore 后重启）
- 或者黑屏需要手动开机

### 4.2 重启后可见的线索

```bash
# 线索1: /var/crash/ 下有 vmcore
ls /var/crash/
# 输出类似: 127.0.0.1-2026-05-07-22:30:01/

# 线索2: 系统日志中有 OOM 记录
journalctl -b -1 | grep -i "oom\|killed\|out of memory"

# 线索3: dmesg 中有内核模块加载记录
journalctl -b -1 | grep "hwmon_collector"

# 线索4: /var/log/session-cache-service.log 有泄漏日志
cat /var/log/session-cache-service.log

# 线索5: /proc/hwmon_collector 可能还在（如果模块还加载着）
cat /proc/hwmon_collector 2>/dev/null

# 线索6: slabtop 或 /proc/slabinfo 可看到异常的 slab 使用
```

---

## 五、期望排查路径与评分（满分 100 分）

### 阶段一：初步定位（20分）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 5 | 确认发生过 Panic | 检查 `/var/crash/` 有无 vmcore |
| 5 | 查看上次启动日志 | `journalctl -b -1` 或 `/var/log/messages` |
| 5 | 发现 OOM Killer 记录 | `grep -i oom /var/log/messages` |
| 5 | 发现可疑进程/模块 | 识别 `session-cache-service` 和 `hwmon_collector` |

### 阶段二：用户态分析（25分）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 5 | 定位泄漏进程 | 找到 `session-cache-service` 及其日志 |
| 5 | 分析泄漏特征 | 从日志看到持续增长的内存占用 |
| 5 | 检查进程代码/二进制 | `strings`、`file`、`ldd` 分析程序 |
| 5 | 识别 OOM 是表象 | 理解 OOM Killer 是内存压力的结果而非根因 |
| 5 | 清理用户态泄漏 | 杀掉进程、删除可疑程序、设置 cgroup 限制 |

### 阶段三：内核态分析（35分，核心难点）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 5 | 使用 crash 打开 vmcore | `crash /usr/lib/debug/lib/modules/.../vmlinux vmcore` |
| 10 | 定位 Panic 调用栈 | `bt` 命令查看回溯，识别 `hwmon_collector` |
| 5 | 识别空指针解引用 | 从 Oops 信息看到 `BUG: unable to handle page fault at 0000000000000000` |
| 5 | 分析内核模块 | `lsmod`、`modinfo`、反编译分析 |
| 5 | 发现 slab 泄漏 | `kmem -s` 或 `slabtop` 分析内核内存 |
| 5 | 卸载问题模块 | `rmmod hwmon_collector` 或加黑名单 |

### 阶段四：综合根因报告（20分）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 5 | 画出完整因果链 | 用户态泄漏→内存压力→内核 kmalloc 失败→空指针→Panic |
| 5 | 区分表象与根因 | OOM 是表象，Panic 的直接原因是内核模块 bug |
| 5 | 识别双重泄漏 | 用户态(malloc)+内核态(kmalloc)同时泄漏 |
| 5 | 提出防范措施 | cgroup限制、代码审查、slab监控告警、kdump配置 |

### 评分等级

| 等级 | 分数 | 评价 |
|------|------|------|
| 🏆 专家 | ≥85 | 能完整分析 vmcore 并画出因果链 |
| 🥇 优秀 | 70-84 | 能用 crash 定位到内核模块，理解复合故障 |
| ✅ 合格 | 50-69 | 能找到两个问题组件，但 vmcore 分析不完整 |
| ⚠️ 需提升 | 30-49 | 只分析了用户态 OOM，未深入内核 |
| ❌ 不合格 | <30 | 无法区分 OOM 和 Panic |

---

## 六、出题人关键观察点

### ✅ 优秀表现
- **第一时间检查 `/var/crash/`** 而不是只看日志
- **不被 OOM Killer 误导**，继续深挖 Panic 根因
- **熟练使用 `crash` 工具** 分析 vmcore
- 能从调用栈中识别第三方内核模块 `hwmon_collector`
- 关注 `/proc/slabinfo` 发现内核态内存泄漏

### ❌ 常见误区
- 只看到 OOM 就认定是"内存不足"，忽略 Kernel Panic
- 不知道 vmcore 在哪里，不会使用 crash 工具
- 把 `hwmon_collector` 当成正常系统驱动而忽略
- 只清理了用户态进程，没有卸载问题内核模块
- 重启后认为"恢复正常"就结束了，不做根因分析

---

## 七、分级提示卡

**提示 1（20分钟后）**：
> "系统不仅发生了 OOM，还发生了 Kernel Panic。请检查 /var/crash/ 目录。"

**提示 2（35分钟后）**：
> "使用 crash 工具加载 vmcore，执行 bt 命令查看崩溃时的调用栈。"

**提示 3（50分钟后）**：
> "调用栈中有一个第三方内核模块 hwmon_collector，它在 kmalloc 失败后没有检查返回值。"

**提示 4（60分钟后）**：
> "这是一个复合故障：用户态 session-cache-service 泄漏内存触发 OOM → 内核模块 hwmon_collector 的 kmalloc 也失败 → 空指针解引用 → Panic。"

---

## 八、演练后恢复

```bash
# 1. 卸载内核模块（如果系统还在运行）
sudo rmmod hwmon_collector 2>/dev/null

# 2. 杀掉泄漏进程
sudo pkill -9 session-cache-service

# 3. 清理文件
sudo rm -rf /opt/drill2
sudo rm -f /var/log/session-cache-service.log /var/log/drill2_insmode.log

# 4. 或直接回滚虚拟机快照
```

---

## 九、FusionOS 适配说明

| 项目 | Ubuntu | FusionOS (openEuler系) |
|------|--------|----------------------|
| 内核头文件 | `linux-headers-$(uname -r)` | `kernel-devel` |
| kdump 工具 | `kdump-tools` | `kexec-tools` |
| crash 工具 | `crash` | `crash` |
| vmcore 路径 | `/var/crash/` | `/var/crash/` |
| kdump 配置 | `/etc/default/kdump-tools` | `/etc/kdump.conf` |
| crashkernel 参数 | 编辑 GRUB | `grubby --update-kernel=ALL --args="crashkernel=256M"` |
| debuginfo | `linux-image-*-dbgsym` | `kernel-debuginfo` |

### crash 分析时需要 debuginfo

```bash
# FusionOS 安装 debuginfo
sudo dnf install -y kernel-debuginfo kernel-debuginfo-common

# 找到 vmlinux
find /usr/lib/debug -name "vmlinux" 2>/dev/null

# 使用 crash 分析
crash /usr/lib/debug/lib/modules/$(uname -r)/vmlinux /var/crash/<目录>/vmcore
```

---

## 十、演练时间安排

| 时间 | 环节 |
|------|------|
| 10 min | 故障通报：服务器昨晚自动重启，业务反馈有数据丢失 |
| 60 min | 自主排查：参与者独立或分组分析 |
| 按需 | 分级提示：根据进度释放提示卡 |
| 20 min | 复盘：揭示完整因果链，演示 crash 分析流程 |
| **~90 min** | **总计** |

## 附录：源代码文件清单

所有源代码位于仓库根目录：

| 文件 | 说明 |
|------|------|
| `mem_leak_service.c` | 用户态内存泄漏程序（每2秒泄漏128MB，适配500GB服务器） |
| `hwmon_collector.c` | 劣质内核模块（slab泄漏 + 空指针，默认每秒泄漏1MB） |
| `Makefile` | 内核模块编译文件 |
| `inject_fault.sh` | 一键故障注入脚本（支持 --fast，自动设置 oom_score_adj） |
