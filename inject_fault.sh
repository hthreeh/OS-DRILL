#!/bin/bash
# inject_fault.sh - 故障注入一键脚本（出题人使用）
# 用法: sudo bash inject_fault.sh [--fast]
#   --fast: 快速模式，10秒后立即加载内核模块（调试用）

DRILL_DIR="/opt/drill2"
FAST_MODE=0
LEAK_PID=""
INSMOD_PID=""
MODULE_LOADED=0

if [ "$1" = "--fast" ]; then
    FAST_MODE=1
fi

# --- 清理函数（Ctrl+C 或脚本退出时调用） ---
cleanup() {
    echo ""
    echo "[清理] 正在停止故障注入..."
    # 杀掉延迟加载内核模块的后台进程
    if [ -n "$INSMOD_PID" ] && kill -0 "$INSMOD_PID" 2>/dev/null; then
        kill "$INSMOD_PID" 2>/dev/null
        echo "  已终止 insmod 后台进程 (PID: ${INSMOD_PID})"
    fi
    # 杀掉用户态泄漏进程
    if [ -n "$LEAK_PID" ] && kill -0 "$LEAK_PID" 2>/dev/null; then
        kill "$LEAK_PID" 2>/dev/null
        echo "  已终止 session-cache-service (PID: ${LEAK_PID})"
    fi
    # 卸载内核模块（如果已加载）
    if [ "$MODULE_LOADED" -eq 1 ]; then
        rmmod hwmon_collector 2>/dev/null && echo "  已卸载 hwmon_collector 模块"
    fi
    echo "[清理] 完成"
    exit 0
}

trap cleanup SIGINT SIGTERM EXIT

echo "============================================"
echo "  故障演练 #2 - 注入脚本"
echo "  ⚠️  本脚本将导致系统最终 Kernel Panic"
echo "============================================"

# 0. 检查权限
if [ "$(id -u)" -ne 0 ]; then
    echo "❌ 请使用 root 权限运行"; exit 1
fi

if [ ! -f "${DRILL_DIR}/session-cache-service" ]; then
    echo "❌ 未找到 ${DRILL_DIR}/session-cache-service，请先编译"; exit 1
fi

if [ ! -f "${DRILL_DIR}/hwmon_collector.ko" ]; then
    echo "❌ 未找到 ${DRILL_DIR}/hwmon_collector.ko，请先编译"; exit 1
fi

# 检查模块是否已加载
if lsmod | grep -q hwmon_collector; then
    echo "❌ hwmon_collector 模块已加载，请先 rmmod hwmon_collector"; exit 1
fi

# 1. 确保 panic_on_oops=1（空指针 Oops 必须升级为 Panic 才能触发 kdump）
CURRENT_PANIC_ON_OOPS=$(cat /proc/sys/kernel/panic_on_oops)
if [ "$CURRENT_PANIC_ON_OOPS" != "1" ]; then
    echo "[准备] 设置 panic_on_oops=1 ..."
    echo 1 > /proc/sys/kernel/panic_on_oops
fi

# 确保 Panic 后自动重启（10秒后）
echo 10 > /proc/sys/kernel/panic

# 2. 检查 kdump
if ! systemctl is-active kdump &>/dev/null; then
    echo ""
    echo "⚠️  kdump 未运行，Panic 后将无法生成 vmcore！"
    echo "   建议先执行: systemctl start kdump"
    read -p "是否继续? (y/N) " confirm
    [ "$confirm" != "y" ] && exit 0
fi

# 3. 检查可用内存，计算预估时间（使用 available 而非 total）
TOTAL_MEM_MB=$(free -m | awk '/^Mem:/{print $2}')
AVAIL_MEM_MB=$(free -m | awk '/^Mem:/{print $7}')
# 用户态每2秒吃128MB
FILL_TIME_SEC=$(( AVAIL_MEM_MB / 128 * 2 ))
# 内核模块应在可用内存消耗到 30% 时加载（500GB 服务器需要更早加载）
LEAK_DELAY=$(( FILL_TIME_SEC * 30 / 100 ))

echo ""
echo "📊 系统总内存: ${TOTAL_MEM_MB} MB, 可用: ${AVAIL_MEM_MB} MB"
echo "⏱️  预估内存填满时间: ~$(( FILL_TIME_SEC / 60 )) 分钟"
echo "⏱️  内核模块将在 ${LEAK_DELAY} 秒后加载 (~$(( LEAK_DELAY / 60 )) 分钟)"

if [ "$FAST_MODE" -eq 1 ]; then
    LEAK_DELAY=10
    echo "🚀 快速模式: 内核模块将在 10 秒后加载"
fi

# 4. 启动用户态内存泄漏服务
echo ""
echo "[1/3] 启动 session-cache-service（用户态内存泄漏）..."
cd ${DRILL_DIR}
nohup ./session-cache-service > /var/log/session-cache-service.log 2>&1 &
LEAK_PID=$!

# 降低泄漏进程的 OOM 评分，防止被 OOM Killer 提前杀掉
if [ -f "/proc/${LEAK_PID}/oom_score_adj" ]; then
    echo -1000 > /proc/${LEAK_PID}/oom_score_adj
fi

echo "  PID: ${LEAK_PID}"
echo "  日志: /var/log/session-cache-service.log"

# 5. 延迟后加载内核模块（独立日志，不混入业务日志）
echo ""
echo "[2/3] ${LEAK_DELAY} 秒后自动加载 hwmon_collector 内核模块..."

nohup bash -c "
    sleep ${LEAK_DELAY}
    echo \"[\$(date '+%Y-%m-%d %H:%M:%S')] loading hwmon_collector kernel module...\" >> /var/log/drill2_insmode.log
    insmod ${DRILL_DIR}/hwmon_collector.ko collect_interval=1 alloc_size=1048576 2>>/var/log/drill2_insmode.log
    if [ \$? -eq 0 ]; then
        echo \"[\$(date '+%Y-%m-%d %H:%M:%S')] hwmon_collector loaded successfully\" >> /var/log/drill2_insmode.log
    else
        echo \"[\$(date '+%Y-%m-%d %H:%M:%S')] ERROR: hwmon_collector insmod FAILED\" >> /var/log/drill2_insmode.log
    fi
" &>/dev/null &
INSMOD_PID=$!

echo "  延迟 insmod 后台进程 PID: ${INSMOD_PID}"
echo "  insmod 日志: /var/log/drill2_insmode.log"

echo "[3/3] 故障注入完成！"
echo ""
echo "📋 故障链时间线："
echo "  T+0s       : 用户态泄漏启动，每2秒消耗 128MB"
echo "  T+${LEAK_DELAY}s    : 内核模块加载，每秒额外消耗 1MB 内核内存"
echo "  T+?        : OOM Killer 出动（泄漏进程受 oom_score_adj=-1000 保护）"
echo "  T+?        : 内核模块 kmalloc 返回 NULL → 空指针 Oops → Panic"
echo ""
echo "💡 取消演练: kill ${LEAK_PID}; kill ${INSMOD_PID}; rmmod hwmon_collector 2>/dev/null"
echo "💡 如果等不及，手动加速:"
echo "  insmod ${DRILL_DIR}/hwmon_collector.ko collect_interval=1 alloc_size=4194304"
