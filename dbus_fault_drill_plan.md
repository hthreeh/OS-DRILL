# D-Bus 级联故障演练方案

> **演练场景**：模拟 `/etc/passwd` 系统用户丢失导致 D-Bus 服务崩溃及系统级联故障
> **目标系统**：FusionOS（测试服务器）
> **难度等级**：⭐⭐⭐⭐ (中高)
> **预计排查时间**：30-60 分钟

---

## 一、演练背景故事（发给参与者）

> 某日早上，运维同事反馈测试服务器无法 SSH 登录。通过 VMware/iLO/IPMI 控制台连接后，发现系统卡在启动阶段，
> 大量服务报 `[FAILED]`。已知昨晚有自动化脚本在该服务器上执行过用户清理任务。
> 请排查故障原因并恢复系统正常运行。

---

## 二、演练前准备（出题人操作）

### 2.1 前置条件检查

```bash
# ===== 以 root 身份执行 =====

# 1. 确认系统版本
cat /etc/os-release

# 2. 确认使用 systemd
systemctl --version

# 3. 确认 dbus 服务正常
systemctl status dbus

# 4. 记录当前 passwd 行数（用于验收恢复结果）
wc -l /etc/passwd
cat /etc/passwd > /tmp/passwd_linecount_check
```

### 2.2 创建安全网（⚠️ 必做，防止翻车）

> [!CAUTION]
> 以下备份步骤**必须在注入故障前完成**，否则可能导致测试服务器无法恢复！

```bash
# ===== 安全备份 =====

# 1. 备份关键文件到 /root/.drill_backup/（参与者不知道这个目录）
mkdir -p /root/.drill_backup
cp /etc/passwd /root/.drill_backup/passwd.bak
cp /etc/shadow /root/.drill_backup/shadow.bak
cp /etc/group /root/.drill_backup/group.bak
cp /etc/gshadow /root/.drill_backup/gshadow.bak
chmod 600 /root/.drill_backup/*

# 2. 记录当前所有系统用户（用于评判恢复完整性）
getent passwd > /root/.drill_backup/full_passwd_dump.txt
getent group > /root/.drill_backup/full_group_dump.txt

# 3. 创建紧急恢复脚本（万一参与者搞不定）
cat > /root/.drill_backup/emergency_restore.sh << 'RESTORE_EOF'
#!/bin/bash
echo "===== 紧急恢复开始 ====="
cp /root/.drill_backup/passwd.bak /etc/passwd
cp /root/.drill_backup/shadow.bak /etc/shadow
cp /root/.drill_backup/group.bak /etc/group
cp /root/.drill_backup/gshadow.bak /etc/gshadow
chmod 644 /etc/passwd /etc/group
chmod 640 /etc/shadow /etc/gshadow
chgrp root /etc/shadow
restorecon /etc/passwd /etc/shadow /etc/group 2>/dev/null
systemctl restart dbus
systemctl restart systemd-logind
systemctl restart rsyslog
systemctl restart systemd-resolved 2>/dev/null
systemctl restart sshd || systemctl restart ssh
echo "===== 恢复完成，请验证 SSH 登录 ====="
RESTORE_EOF
chmod 700 /root/.drill_backup/emergency_restore.sh

echo "✅ 安全网准备完毕"
```

> [!TIP]
> **建议额外操作**：如果是虚拟机，在注入故障前**打一个快照**，这是最可靠的回滚手段。

---

## 三、故障注入（出题人操作）

> [!WARNING]
> 以下操作会导致系统无法正常登录，请确保你有**带外管理通道**（控制台/IPMI/VNC）可以访问服务器。

### 3.1 方案 A：完整复现（推荐，最接近真实场景）

模拟 `/etc/passwd` 被覆写，只保留基础用户，删除所有 systemd 服务用户：

```bash
# ===== 故障注入脚本（FusionOS / openEuler 版本） =====

# 0. 先确认本系统实际存在哪些服务用户（必须先执行！）
echo "=== 当前系统服务用户 ==="
grep -E "^(dbus|messagebus|polkitd|sshd|chrony|systemd-|avahi|colord|rtkit|gdm|unbound|setroubleshoot|clevis|cockpit-ws|flatpak|tss|gluster|libstoragemgmt|geoclue|rpc|abrt|adm|halt|shutdown|operator):" /etc/passwd
echo "========================="
echo "请根据上面的输出调整下方要保留的用户列表"

# 1. 构造被"破坏"的 passwd 文件（只保留最基础的用户）
# 注意：openEuler/FusionOS 的基础用户与 Ubuntu 不同
cat > /tmp/broken_passwd << 'EOF'
root:x:0:0:root:/root:/bin/bash
bin:x:1:1:bin:/bin:/sbin/nologin
daemon:x:2:2:daemon:/sbin:/sbin/nologin
adm:x:3:4:adm:/var/adm:/sbin/nologin
lp:x:4:7:lp:/var/spool/lpd:/sbin/nologin
sync:x:5:0:sync:/sbin:/bin/sync
shutdown:x:6:0:shutdown:/sbin:/sbin/shutdown
halt:x:7:0:halt:/sbin:/sbin/halt
mail:x:8:12:mail:/var/spool/mail:/sbin/nologin
operator:x:11:0:operator:/root:/sbin/nologin
games:x:12:100:games:/usr/games:/sbin/nologin
ftp:x:14:50:FTP User:/var/ftp:/sbin/nologin
nobody:x:65534:65534:Kernel Overflow User:/:/sbin/nologin
EOF

# 2. 备份并覆盖 passwd 文件
cp /etc/passwd /etc/passwd.pre_drill
cp /tmp/broken_passwd /etc/passwd
chmod 644 /etc/passwd

# 3. 同步删除 shadow 中对应的服务用户条目
cp /etc/shadow /etc/shadow.pre_drill
# 保留与 broken_passwd 一致的用户 shadow 条目
KEEP_USERS="root|bin|daemon|adm|lp|sync|shutdown|halt|mail|operator|games|ftp|nobody"
grep -E "^(${KEEP_USERS}):" /etc/shadow.pre_drill > /etc/shadow
chmod 640 /etc/shadow
chgrp root /etc/shadow

# 4. 恢复 SELinux 上下文（FusionOS 可能启用 SELinux）
restorecon /etc/passwd /etc/shadow 2>/dev/null

# 5. 停止 dbus 触发级联故障
systemctl stop dbus

# 6. 清理痕迹
rm -f /tmp/broken_passwd
history -c

echo "💀 故障已注入，重启后生效"
echo "执行 reboot 使故障完全展现"
```

然后执行：
```bash
reboot
```

### 3.2 方案 B：轻量版（只删 dbus 用户，故障范围可控）

如果担心影响太大，可以只删除最关键的几个用户：

```bash
# 只删除 dbus 相关用户（最小化注入，FusionOS/openEuler 版本）
cp /etc/passwd /etc/passwd.bak_visible  # 故意留个不完整的备份
cp /etc/shadow /etc/shadow.bak_visible

# FusionOS 的 dbus 用户名可能是 dbus 或 messagebus，先确认
DBUS_USER=$(grep -E "^(dbus|messagebus):" /etc/passwd | cut -d: -f1)
if [ -z "$DBUS_USER" ]; then
    echo "未找到 dbus 用户，当前系统可能使用其他用户名"
    exit 1
fi
echo "检测到 dbus 用户: ${DBUS_USER}"

sed -i "/^${DBUS_USER}:/d" /etc/passwd
sed -i "/^${DBUS_USER}:/d" /etc/shadow
sed -i '/^polkitd:/d' /etc/passwd
sed -i '/^polkitd:/d' /etc/shadow
sed -i '/^chrony:/d' /etc/passwd
sed -i '/^chrony:/d' /etc/shadow

# 删除 dbus 运行目录
rm -rf /run/dbus

# 重启
reboot
```

### 3.3 方案 C：进阶版（增加 DNS 故障，提高难度）

在方案 A 基础上，额外破坏 DNS 配置：

```bash
# 在方案 A 的基础上追加：
rm -f /etc/resolv.conf
# 如果是 symlink 到 systemd-resolved，创建一个空文件
touch /etc/resolv.conf
```

> 这会导致参与者在修复过程中**无法使用 dnf/apt 安装工具**，需要离线修复，难度更高。

---

## 四、故障现象（参与者会看到的）

重启后，参与者通过控制台会看到类似以下启动画面：

```
[FAILED] Failed to start power-profiles-daemon.service - Power Profiles daemon.
[FAILED] Failed to start bluetooth.service - Bluetooth service.
[FAILED] Failed to start rsyslog.service - System Logging Service.
[FAILED] Failed to start dbus.service - D-Bus System Message Bus.
[FAILED] Failed to start dbus.service - D-Bus System Message Bus.
[FAILED] Failed to listen on dbus.socket - D-Bus System Message Bus Socket.
[DEPEND] Dependency failed for bluetooth.service
[DEPEND] Dependency failed for power-profiles-daemon.service
[FAILED] Failed to start rsyslog.service - System Logging Service.
```

### SSH 登录失败

```
$ ssh user@test-server
user@test-server's password:
Permission denied, please try again.
```

### 控制台登录

- 如果用方案 A：普通用户登录失败（用户不存在）
- root 可以登录（passwd 中保留了 root）
- 但系统大量服务异常

---

## 五、期望的排查路径（评分标准）

### 第一阶段：定位问题（15分，满分 15）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 3分 | 观察启动错误 | 识别出 dbus.service 是核心故障 |
| 3分 | 查看 dbus 日志 | `journalctl -xeu dbus.service` |
| 5分 | 定位根因 | 发现 `Could not get UID and GID for username "messagebus"` |
| 4分 | 关联分析 | 检查 `/etc/passwd`，发现系统用户丢失 |

### 第二阶段：恢复服务（25分，满分 25）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 5分 | 恢复 messagebus 用户 | `groupadd + useradd messagebus` |
| 3分 | 修复目录权限 | `mkdir -p /run/dbus && chown messagebus:messagebus /run/dbus` |
| 5分 | 启动 dbus | `systemctl start dbus` |
| 5分 | 恢复其他系统用户 | 批量创建 syslog, systemd-resolve 等 |
| 4分 | 启动依赖服务 | `systemctl start rsyslog systemd-resolved sshd` |
| 3分 | 验证恢复 | `systemctl --failed` 检查 |

### 第三阶段：恢复用户登录（10分，满分 10）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 5分 | 恢复/创建业务用户 | `useradd -m -s /bin/bash -G sudo <user>` |
| 3分 | 设置密码 | `passwd <user>` |
| 2分 | 验证 SSH 登录 | 从外部 SSH 成功登录 |

### 第四阶段：根因分析（10分，加分项）

| 分值 | 检查项 | 期望操作 |
|------|--------|----------|
| 3分 | 分析故障原因 | 检查 auth.log, bash_history |
| 3分 | 识别级联关系 | 画出 passwd→dbus→服务 的依赖链 |
| 4分 | 提出防范措施 | 如 chattr +i, 备份策略, 权限控制等 |

### 总分：60 分

| 等级 | 分数 | 评价 |
|------|------|------|
| 🏆 优秀 | ≥50 | 全面排查，快速恢复，有防范意识 |
| ✅ 合格 | 35-49 | 能定位问题并恢复核心服务 |
| ⚠️ 需提升 | 20-34 | 能发现问题但恢复不完整 |
| ❌ 不合格 | <20 | 无法定位核心问题 |

---

## 六、出题人观察要点

演练过程中，出题人应关注参与者以下行为：

### ✅ 优秀表现
- 第一时间查看 `journalctl` 而不是盲目重启
- 能识别出 dbus 是其他服务的上游依赖
- 检查 `/etc/passwd` 完整性
- 批量创建用户而不是逐个手动排查
- 修复后做全面的 `systemctl --failed` 检查

### ❌ 常见误区
- 反复重启系统期望自愈
- 只关注下游服务（如 bluetooth），忽略 dbus 根因
- 尝试重装系统而非修复
- 不检查 `/etc/passwd`，只盯着服务配置文件
- 恢复 dbus 后忘记恢复其他系统用户

---

## 七、演练后恢复（出题人操作）

如果参与者成功修复 → 验证通过后，用安全备份**恢复到标准状态**：

```bash
bash /root/.drill_backup/emergency_restore.sh
```

如果参与者未能修复 → 直接执行恢复脚本或**回滚虚拟机快照**。

---

## 八、FusionOS 适配说明

> [!NOTE]
> FusionOS 基于 openEuler/CentOS，与 Ubuntu 的差异需要注意：

| 差异项 | Ubuntu | FusionOS (openEuler系) |
|--------|--------|----------------------|
| 包管理 | apt | dnf / yum |
| SSH 服务名 | ssh | sshd |
| shadow 组 | shadow | root |
| dbus 用户名 | messagebus | dbus (优先) 或 messagebus |
| systemd-resolved | 默认启用 | 可能未启用 |
| 默认防火墙 | ufw | firewalld |

### FusionOS 注入前请先确认：

```bash
# 确认 dbus 用户名
grep -E "^(messagebus|dbus):" /etc/passwd

# 确认 SSH 服务名
systemctl status sshd

# 确认有哪些 systemd 服务用户
grep -E "^systemd-" /etc/passwd

# 根据实际输出调整注入脚本中要删除的用户名
```

### FusionOS 注入脚本调整

```bash
# FusionOS 版本 - 查看实际的系统用户后再操作
# 典型的 openEuler/FusionOS 系统用户列表：
grep -E "^(dbus|messagebus|polkitd|sshd|chrony|systemd-|avahi|colord|rtkit|gdm|unbound|setroubleshoot)" /etc/passwd

# 将查到的用户从 passwd 和 shadow 中同步删除
# 例如：
for user in dbus polkitd chrony systemd-coredump systemd-resolve systemd-network systemd-timesync; do
  sed -i "/^${user}:/d" /etc/passwd
  sed -i "/^${user}:/d" /etc/shadow
done

# 删除 dbus 运行目录
rm -rf /run/dbus

# 恢复 SELinux 上下文（FusionOS 可能启用 SELinux）
restorecon /etc/passwd /etc/shadow 2>/dev/null

reboot
```

---

## 九、演练时间安排建议

| 时间 | 环节 | 内容 |
|------|------|------|
| 10 min | 故障通报 | 发放背景故事，参与者开始排查 |
| 40 min | 自主排查 | 参与者独立或分组排查修复 |
| 5 min | 提示环节 | 如果卡住超过 20 分钟，给第一个提示 |
| 15 min | 复盘总结 | 揭示根因，讲解完整因果链，分享防范措施 |
| 总计 | **~70 min** | |

### 分级提示卡（参与者卡住时使用）

**提示 1（20分钟后）**：
> "请重点关注 dbus 服务的错误日志，使用 `journalctl -xeu dbus` 查看。"

**提示 2（30分钟后）**：
> "D-Bus 服务启动需要一个特定的系统用户，检查一下 `/etc/passwd` 文件是否完整。"

**提示 3（40分钟后）**：
> "系统用户 `dbus`（或 `messagebus`）丢失了，需要手动重建：`useradd -r -s /sbin/nologin <username>`"
