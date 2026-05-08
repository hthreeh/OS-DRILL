#!/bin/bash
# inject_storage_fault.sh - 存储层故障注入脚本（出题人使用）
# 用法: sudo bash inject_storage_fault.sh [--fast]
#   --fast: 快速模式，5秒后启用 bio_corruptor（调试用）

DRILL_DIR="/opt/drill3"
FAST_MODE=0
MODULE_LOADED=0
TAMPER_PID=""
DM_DEVICE="drill3_data"
LOOP_DEV=""

if [ "$1" = "--fast" ]; then
    FAST_MODE=1
fi

# --- 清理函数 ---
cleanup() {
    echo ""
    echo "[清理] 正在停止存储故障注入..."

    # 停止数据篡改服务
    if [ -n "$TAMPER_PID" ] && kill -0 "$TAMPER_PID" 2>/dev/null; then
        kill "$TAMPER_PID" 2>/dev/null
        echo "  已停止 integrity-checker (PID: ${TAMPER_PID})"
    fi
    pkill -f integrity-checker 2>/dev/null

    # 卸载 bio_corruptor 模块
    if [ "$MODULE_LOADED" -eq 1 ]; then
        rmmod bio_corruptor 2>/dev/null && echo "  已卸载 bio_corruptor 模块"
    fi

    # 移除 dm 设备
    dmsetup remove "${DM_DEVICE}" 2>/dev/null && echo "  已移除 dm-flakey 设备"

    # 释放 loop 设备
    if [ -n "$LOOP_DEV" ]; then
        losetup -d "$LOOP_DEV" 2>/dev/null && echo "  已释放 loop 设备"
    fi

    # 卸载挂载点
    umount /mnt/drill3_data 2>/dev/null

    echo "[清理] 完成"
    exit 0
}

trap cleanup SIGINT SIGTERM EXIT

echo "============================================"
echo "  故障演练 #3 - 存储层故障注入脚本"
echo "  ⚠️  本脚本将导致数据静默损坏"
echo "============================================"

# 0. 检查权限
if [ "$(id -u)" -ne 0 ]; then
    echo "❌ 请使用 root 权限运行"; exit 1
fi

# 检查依赖
for cmd in dmsetup losetup; do
    if ! command -v "$cmd" &>/dev/null; then
        echo "❌ 缺少命令: $cmd (请安装 device-mapper)"; exit 1
    fi
done

if [ ! -f "${DRILL_DIR}/bio_corruptor.ko" ]; then
    echo "❌ 未找到 ${DRILL_DIR}/bio_corruptor.ko，请先编译"; exit 1
fi

if [ ! -f "${DRILL_DIR}/integrity-checker" ]; then
    echo "❌ 未找到 ${DRILL_DIR}/integrity-checker，请先编译"; exit 1
fi

# 1. 创建回环设备和 dm-flakey 映射
echo ""
echo "[1/5] 创建测试存储设备..."

# 创建 1GB 的稀疏文件作为块设备后端
DATA_FILE="${DRILL_DIR}/drill3_disk.img"
if [ ! -f "$DATA_FILE" ]; then
    dd if=/dev/zero of="$DATA_FILE" bs=1M count=1024 status=progress 2>&1 | tail -1
fi

# 格式化为 ext4
mkfs.ext4 -F -q "$DATA_FILE"

# 关联回环设备
LOOP_DEV=$(losetup --find --show "$DATA_FILE")
if [ -z "$LOOP_DEV" ]; then
    echo "❌ 无法关联回环设备"; exit 1
fi
echo "  回环设备: ${LOOP_DEV}"

# 获取设备大小（sectors）
DEV_SIZE=$(blockdev --getsz "$LOOP_DEV")

# 创建 dm-flakey 映射:
#   - up_interval=60: 正常运行 60 秒
#   - down_interval=5: 故障窗口 5 秒
#   - 在故障窗口内，所有 I/O 返回错误
dmsetup create "${DM_DEVICE}" --table \
    "0 ${DEV_SIZE} flakey ${LOOP_DEV} 0 60 5"

echo "  dm-flakey 设备: /dev/mapper/${DM_DEVICE} (60s正常/5s故障)"

# 挂载 dm-flakey 设备
mkdir -p /mnt/drill3_data
mount /dev/mapper/"${DM_DEVICE}" /mnt/drill3_data
echo "  已挂载到 /mnt/drill3_data"

# 2. 创建测试数据
echo ""
echo "[2/5] 创建测试业务数据..."
mkdir -p /mnt/drill3_data/app-data
for db in users.db sessions.db config.dat cache.idx transactions.log; do
    {
        echo "# ${db} - business data file"
        echo "version=3.2.1"
        echo "created=$(date -Iseconds)"
        for i in $(seq 1 200); do
            printf "record_%04d=data_%04x_checksum_%04x\n" \
                "$i" "$((i * 0x37))" "$((i * 0x1337 & 0xFFFF))"
        done
    } > "/mnt/drill3_data/app-data/${db}"
done
# 复制到 /var/lib/ 供 data_tamper 使用
cp -r /mnt/drill3_data/app-data /var/lib/app-data 2>/dev/null
echo "  已创建 5 个测试数据文件"

# 3. 加载 bio_corruptor 内核模块（初始禁用）
echo ""
echo "[3/5] 加载 bio_corruptor 内核模块..."
insmod "${DRILL_DIR}/bio_corruptor.ko" corrupt_prob=15
if [ $? -ne 0 ]; then
    echo "❌ bio_corruptor 加载失败"; exit 1
fi
MODULE_LOADED=1
echo "  模块已加载 (默认禁用，需要手动启用)"

# 4. 启动数据篡改服务
echo ""
echo "[4/5] 启动 integrity-checker 服务..."
cd "${DRILL_DIR}"
nohup ./integrity-checker > /dev/null 2>&1 &
TAMPER_PID=$!
echo "  PID: ${TAMPER_PID}"
echo "  日志: /var/log/integrity-checker.log"

# 5. 延迟启用 bio_corruptor
DELAY=120  # 默认 2 分钟后启用
if [ "$FAST_MODE" -eq 1 ]; then
    DELAY=5
    echo "🚀 快速模式: 5 秒后启用 bio_corruptor"
fi

echo ""
echo "[5/5] ${DELAY} 秒后自动启用 bio_corruptor 块设备层损坏..."

nohup bash -c "
    sleep ${DELAY}
    echo 1 > /proc/bio_corruptor
    echo \"[\$(date '+%Y-%m-%d %H:%M:%S')] bio_corruptor enabled\" >> /var/log/integrity-checker.log
" &>/dev/null &

echo ""
echo "============================================"
echo "  故障注入完成！"
echo "============================================"
echo ""
echo "📋 故障源清单："
echo "  ① dm-flakey     : /dev/mapper/${DM_DEVICE} (60s正常/5s I/O错误)"
echo "  ② bio_corruptor : /proc/bio_corruptor (write 数据随机损坏, ${DELAY}s后启用)"
echo "  ③ integrity-checker : PID ${TAMPER_PID} (每30s篡改文件)"
echo ""
echo "📂 测试数据位置："
echo "  块设备层: /mnt/drill3_data/app-data/"
echo "  文件层:   /var/lib/app-data/"
echo ""
echo "🔍 验证损坏："
echo "  md5sum /mnt/drill3_data/app-data/users.db"
echo "  sleep 5"
echo "  md5sum /mnt/drill3_data/app-data/users.db   # 结果应不同"
echo ""
echo "💡 取消演练: kill ${TAMPER_PID}; echo 0 > /proc/bio_corruptor; bash $0 的 cleanup"
