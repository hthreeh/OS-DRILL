#!/bin/bash
# inject_fault.sh - 故障注入一键脚本（出题人使用）
# 用法: sudo bash inject_fault.sh [--fast]
#   --fast: 快速模式，立即加载内核模块，不等待

DRILL_DIR="/opt/drill2"
FAST_MODE=0

if [ "$1" = "--fast" ]; then
    FAST_MODE=1
fi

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

# 3. 检查总内存，计算预估时间
TOTAL_MEM_MB=$(free -m | awk '/^Mem:/{print $2}')
# 用户态每3秒吃8MB
FILL_TIME_SEC=$(( TOTAL_MEM_MB / 8 * 3 ))
# 内核模块应在内存使用到 60% 时加载
LEAK_DELAY=$(( FILL_TIME_SEC * 60 / 100 ))

echo ""
echo "📊 系统内存: ${TOTAL_MEM_MB} MB"
echo "⏱️  预估内存填满时间: ~$(( FILL_TIME_SEC / 60 )) 分钟"
echo "⏱️  内核模块将在 ${LEAK_DELAY} 秒后加载"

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
echo "  PID: ${LEAK_PID}"
echo "  日志: /var/log/session-cache-service.log"

# 5. 延迟后加载内核模块
echo ""
echo "[2/3] ${LEAK_DELAY} 秒后自动加载 hwmon_collector 内核模块..."

nohup bash -c "
    sleep ${LEAK_DELAY}
    echo \"[\$(date '+%H:%M:%S')] loading hwmon_collector kernel module...\" >> /var/log/session-cache-service.log
    insmod ${DRILL_DIR}/hwmon_collector.ko collect_interval=3 alloc_size=524288 2>>/var/log/session-cache-service.log
" &>/dev/null &

echo "[3/3] 故障注入完成！"
echo ""
echo "📋 故障链时间线："
echo "  T+0s     : 用户态泄漏启动，每3秒消耗 8MB"
echo "  T+${LEAK_DELAY}s  : 内核模块加载，每3秒额外消耗 512KB 内核内存"
echo "  T+?      : OOM Killer 杀掉用户态进程（误导项）"
echo "  T+?      : 内核模块 kmalloc 返回 NULL → 空指针 → Panic"
echo ""
echo "💡 如果等不及，手动加速:"
echo "  insmod ${DRILL_DIR}/hwmon_collector.ko collect_interval=1 alloc_size=1048576"
