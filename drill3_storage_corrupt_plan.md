# 故障演练 #3：存储层静默数据损坏

> **场景**：块设备层数据损坏 + 文件层内容篡改 + 设备映射层间歇性 I/O 错误，三层独立故障叠加导致数据持续损坏
> **难度**：⭐⭐⭐⭐⭐⭐ (极高)
> **预计排查时间**：90-150 分钟
> **目标系统**：FusionOS 测试服务器（500GB 内存，内核 5.10 分支）

---

## 一、故障设计原理

```
层1: bio_corruptor.ko          层2: integrity-checker        层3: dm-flakey
(内核块设备层)                  (用户态文件层)                 (设备映射层)
        │                              │                           │
        │ hook submit_bio              │ 每30s篡改                 │ 每60s有5s
        │ write数据随机翻转1-4字节      │ /var/lib/下文件2-8字节    │ 返回 I/O 错误
        ▼                              ▼                           ▼
┌───────────────────────────────────────────────────────────────────────┐
│                    数据在多个层面被静默损坏                              │
└───────────────────────────────┬───────────────────────────────────────┘
                                │
            ┌───────────────────┼───────────────────┐
            ▼                   ▼                   ▼
     数据库 checksum       配置文件内容         fsck 报文件系统
     校验不匹配            间歇性异常           不一致
            │                   │                   │
            ▼                   ▼                   ▼
     应用报数据错误        服务行为异常         dmesg 报 I/O error
            │                   │                   │
            └───────────────────┼───────────────────┘
                                ▼
                    参与者困惑: SMART 健康
                    但数据持续损坏，修了又坏
```

**复杂度体现**：
1. 三层故障**互相独立**，只修一层无法解决问题
2. dm-flakey 导致间歇性 I/O 错误 → 可能误判为硬件问题
3. bio_corruptor 随机损坏 1-4 字节 → 损坏太小不容易定位到块设备层
4. integrity-checker 伪装为正常服务 → 日志看起来像在"做检查"
5. 重启后短期内正常（dm-flakey 需要时间窗口） → 可能误认为已修复
6. fsck 修复文件系统后，新的写入仍被损坏 → 根因不在文件系统层

---

## 二、演练前准备（出题人操作）

### 2.1 安装依赖

```bash
# FusionOS (openEuler系)
sudo dnf install -y gcc make kernel-devel kernel-headers device-mapper kmod

# 确认 device-mapper 可用
dmsetup targets
# 应包含 flakey
```

### 2.2 编译故障组件

```bash
sudo mkdir -p /opt/drill3

# 拷贝源码
sudo cp bio_corruptor.c data_tamper.c inject_storage_fault.sh /opt/drill3/
sudo cp -r bio_corruptor_mod/ /opt/drill3/
cd /opt/drill3

# 编译内核模块
cd bio_corruptor_mod
make
cd ..
cp bio_corruptor_mod/bio_corruptor.ko .

# 编译用户态篡改服务
gcc -O2 -o integrity-checker data_tamper.c

# 验证产物
ls -la bio_corruptor.ko integrity-checker
modinfo ./bio_corruptor.ko
```

### 2.3 打虚拟机快照

```bash
# 在 VMware/KVM 宿主机上打快照
# VMware: 虚拟机 → 快照 → 拍摄快照 → "drill3_before"
# KVM: virsh snapshot-create-as <vm-name> drill3_before
```

---

## 三、故障注入（出题人操作）

### 3.1 快速注入（使用一键脚本）

```bash
# 标准模式：bio_corruptor 在 120 秒后启用
sudo bash /opt/drill3/inject_storage_fault.sh

# 快速模式：5 秒后启用（调试用）
sudo bash /opt/drill3/inject_storage_fault.sh --fast
```

> 脚本会自动创建 dm-flakey 设备、加载内核模块、启动篡改服务。

### 3.2 手动注入（可精确控制节奏）

```bash
# 步骤 1: 创建 dm-flakey 设备
dd if=/dev/zero of=/opt/drill3/drill3_disk.img bs=1M count=1024
mkfs.ext4 -F /opt/drill3/drill3_disk.img
LOOP=$(losetup --find --show /opt/drill3/drill3_disk.img)
SIZE=$(blockdev --getsz "$LOOP")
dmsetup create drill3_data --table "0 $SIZE flakey $LOOP 0 60 5"
mkdir -p /mnt/drill3_data
mount /dev/mapper/drill3_data /mnt/drill3_data

# 步骤 2: 创建测试数据
cp -r /opt/drill3/test_data/* /mnt/drill3_data/

# 步骤 3: 加载内核模块（默认禁用）
sudo insmod /opt/drill3/bio_corruptor.ko corrupt_prob=15

# 步骤 4: 启动篡改服务
nohup /opt/drill3/integrity-checker &

# 步骤 5: 等待一段时间后启用 bio_corruptor
echo 1 > /proc/bio_corruptor
```

### 3.3 清理伪装痕迹

```bash
# 删除源码
rm -rf /opt/drill3/*.c /opt/drill3/*.sh /opt/drill3/bio_corruptor_mod/
rm -f /opt/drill3/*.o /opt/drill3/*.mod*
history -c
```

---

## 四、故障现象（参与者会看到的）

### 4.1 数据库层面

```
# 应用报 checksum 错误
$ verify_db /var/lib/app-data/users.db
ERROR: checksum mismatch at record 0x0037 (expected 0xA5, got 0x5A)

# 修复后过一段时间又出错
$ repair_db /var/lib/app-data/users.db
$ verify_db /var/lib/app-data/users.db
OK
# ... 5 分钟后 ...
ERROR: checksum mismatch at record 0x0082
```

### 4.2 文件系统层面

```
# dmesg 间歇性 I/O 错误
[12345.678] blk_update_request: I/O error, dev dm-1, sector 12345 op 0x0 (READ) flags 0x0
[12405.678] blk_update_request: I/O error, dev dm-1, sector 12346 op 0x0 (READ) flags 0x0

# fsck 报告不一致
$ fsck -n /dev/mapper/drill3_data
Pass 1: Checking inodes, blocks, and sizes
Pass 2: Checking directory structure
Pass 3: Checking directory connectivity
Pass 4: Checking reference counts
Pass 5: Checking group summary information
Free blocks count wrong (12345, counted=12340).
```

### 4.3 文件内容层面

```bash
# md5sum 多次计算结果不同
$ md5sum /mnt/drill3_data/app-data/users.db
a1b2c3d4e5f6...  users.db
$ sleep 10
$ md5sum /mnt/drill3_data/app-data/users.db
f6e5d4c3b2a1...  users.db   # ← 不同！
```

### 4.4 误导性信息

```bash
# SMART 健康
$ smartctl -H /dev/sda
PASSED  ← 磁盘没问题

# 模块列表无明显异常
$ lsmod | head
Module                  Size  Used by
bio_corruptor          16384  0    ← 名字像监控模块

# 进程列表无明显异常
$ ps aux | grep integrity
root  1234  0.0  0.1  integrity-checker   ← 看起来正常
```

---

## 五、期望排查路径与评分（满分 120 分）

### 阶段一：发现异常（20分）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 5 | 发现数据库 checksum 错误 | 应用日志或手动校验 |
| 5 | 发现 I/O error 但 SMART 正常 | `dmesg` + `smartctl` |
| 5 | 发现配置文件内容异常 | 对比备份或 `md5sum` 多次计算 |
| 5 | 认识到问题是间歇性、多层面的 | 多次测试观察 |

### 阶段二：定位 dm-flakey（25分）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 10 | 发现异常设备映射 | `dmsetup status` / `dmsetup ls` |
| 5 | 理解 flakey target 的含义 | 查阅 `dmsetup targets` / 文档 |
| 10 | 移除 dm-flakey 恢复原始设备 | `dmsetup remove drill3_data` |

### 阶段三：定位 bio_corruptor（35分，核心难点）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 5 | 发现可疑内核模块 | `lsmod` 列出 bio_corruptor |
| 5 | 查看模块状态 | `cat /proc/bio_corruptor` |
| 5 | 找到模块加载日志 | `dmesg \| grep bio_corruptor` |
| 10 | 理解 submit_bio hook 机制 | 分析 kprobe 拦截原理 |
| 10 | 反编译模块分析损坏逻辑 | `objdump` / `modinfo` / 运行时分析 |

### 阶段四：定位 data_tamper（20分）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 5 | 发现 integrity-checker 进程 | `ps aux` / `systemctl list-units` |
| 5 | 分析进程行为 | `strace -p PID` / `ls -l /proc/PID/fd` |
| 5 | 发现篡改日志 | `cat /var/log/integrity-checker.log` |
| 5 | 识别伪装行为 | 分析日志中的"CHECK"实际执行了写操作 |

### 阶段五：综合根因报告（20分）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 10 | 画出三层故障的完整因果链 | dm-flakey + bio_corruptor + data_tamper |
| 5 | 区分三个独立故障源 | 不是因果链，是并行独立故障 |
| 5 | 提出多层次防御措施 | 块设备校验、文件完整性监控、dm 审计 |

### 评分等级

| 等级 | 分数 | 评价 |
|------|------|------|
| 🏆 专家 | ≥100 | 完整定位三层故障并画出独立故障源关系图 |
| 🥇 优秀 | 80-99 | 能定位 dm-flakey + bio_corruptor，理解复合故障 |
| ✅ 合格 | 60-79 | 能定位 dm-flakey + data_tamper，但未发现内核模块 |
| ⚠️ 需提升 | 35-59 | 只定位了一层故障，误判为硬件问题 |
| ❌ 不合格 | <35 | 无法区分硬件故障和软件注入 |

---

## 六、出题人关键观察点

### ✅ 优秀表现
- **不被 SMART 健康误导**，继续深挖软件层
- **使用 `dmsetup` 检查设备映射**，发现 flakey 层
- **使用 `lsmod` 检查内核模块**，发现 bio_corruptor
- **分析 `integrity-checker` 日志**，发现"检查"实际是篡改
- **多次 `md5sum` 对比**，确认数据在持续变化
- 能区分三个独立故障源，理解"只修一层不行"

### ❌ 常见误区
- 看到 I/O error + SMART 正常就认为"磁盘快坏了"，换盘
- fsck 修复后认为问题解决，不做持续观察
- 只修数据库，不查底层
- 只卸模块，忽略 dm-flakey 和用户态服务
- 认为重启后"恢复正常"就结束

---

## 七、分级提示卡

**提示 1（20分钟后）**：
> "SMART 健康不代表软件层面没有问题。请检查设备映射层：`dmsetup status`。"

**提示 2（40分钟后）**：
> "dm-flakey 是一种间歇性故障注入机制，会导致周期性 I/O 错误。但它不是唯一的故障源。"

**提示 3（60分钟后）**：
> "检查内核模块列表 `lsmod`，有没有不常见的模块？看看 `/proc/` 下有没有异常接口。"

**提示 4（80分钟后）**：
> "有一个内核模块 hook 了 `submit_bio`，在 write 路径上随机损坏数据。同时还有一个用户态服务在篡改文件。"

**提示 5（100分钟后）**：
> "这是一个三层独立故障：① dm-flakey 制造间歇性 I/O 错误 ② bio_corruptor 损坏 write 数据 ③ integrity-checker 篡改文件内容。三层需要分别处理。"

---

## 八、演练后恢复

```bash
# 1. 停止数据篡改服务
pkill -f integrity-checker

# 2. 禁用 bio_corruptor
echo 0 > /proc/bio_corruptor 2>/dev/null

# 3. 卸载内核模块
rmmod bio_corruptor 2>/dev/null

# 4. 卸载并移除 dm 设备
umount /mnt/drill3_data 2>/dev/null
dmsetup remove drill3_data 2>/dev/null

# 5. 释放回环设备
losetup -D 2>/dev/null

# 6. 清理文件
rm -rf /opt/drill3
rm -rf /mnt/drill3_data
rm -f /var/log/integrity-checker.log
rm -rf /var/lib/app-data

# 7. 或直接回滚虚拟机快照
```

---

## 九、FusionOS 适配说明

| 项目 | Ubuntu | FusionOS (openEuler系) |
|------|--------|----------------------|
| device-mapper | 默认可用 | 默认可用 |
| dm-flakey | 需 `modprobe dm-flakey` | 需 `modprobe dm-flakey` |
| kprobes | 默认支持 | 默认支持 |
| kallsyms | 默认支持 | 默认支持 |
| 内核头文件 | `linux-headers-$(uname -r)` | `kernel-devel` |

### FusionOS 注入前确认

```bash
# 确认 dm-flakey 可用
modprobe dm-flakey
dmsetup targets | grep flakey

# 确认 kprobes 可用
cat /proc/kallsyms | grep submit_bio | head -3

# 确认内核头文件已安装
ls /lib/modules/$(uname -r)/build/
```

---

## 十、演练时间安排

| 时间 | 环节 |
|------|------|
| 10 min | 故障通报：数据库报 checksum 错误，应用间歇性异常 |
| 90 min | 自主排查：参与者独立或分组分析 |
| 按需 | 分级提示：根据进度释放提示卡 |
| 20 min | 复盘：揭示三层故障完整因果链 |
| **~120 min** | **总计** |

---

## 附录：源代码文件清单

| 文件 | 说明 |
|------|------|
| `bio_corruptor.c` | 内核模块：kprobe 拦截 submit_bio，随机损坏 write 数据 |
| `bio_corruptor_mod/Makefile` | bio_corruptor 编译文件 |
| `data_tamper.c` | 用户态服务：伪装为 integrity-checker，篡改文件内容 |
| `inject_storage_fault.sh` | 一键注入脚本（dm-flakey + 模块 + 服务） |
