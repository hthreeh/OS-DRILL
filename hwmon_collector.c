/*
 * hwmon_collector.c - 硬件监控数据采集驱动（含缺陷模拟）
 *
 * 编译: make
 * 加载: sudo insmod hwmon_collector.ko [collect_interval=5] [alloc_size=1048576]
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/version.h>
#include <linux/workqueue.h>
#include <linux/slab.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/jiffies.h>
#include <linux/list.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("HWMon-Team");
MODULE_DESCRIPTION("Hardware Monitoring Data Collector");
MODULE_VERSION("1.0.3");

/* --- 可调参数 --- */
static int collect_interval = 5;
static int alloc_size = 1024 * 1024;
module_param(collect_interval, int, 0644);
MODULE_PARM_DESC(collect_interval, "Data collection interval in seconds (default: 5)");
module_param(alloc_size, int, 0644);
MODULE_PARM_DESC(alloc_size, "Allocation size per collection in bytes (default: 1048576)");

/* --- 数据结构 --- */
struct sensor_record {
    struct list_head list;
    unsigned long timestamp;
    unsigned long seq_no;
    char *data_buf;
    size_t data_len;
};

/* --- 全局变量 --- */
static LIST_HEAD(record_list);
static unsigned long total_records = 0;
static unsigned long total_bytes = 0;
static struct delayed_work collector_work;
static struct workqueue_struct *collector_wq;
static struct proc_dir_entry *proc_entry;

/* --- /proc 接口 --- */
static int hwmon_proc_show(struct seq_file *m, void *v)
{
    seq_printf(m, "===== HWMon Collector Statistics =====\n");
    seq_printf(m, "Driver Version  : 1.0.3\n");
    seq_printf(m, "Collect Interval: %d seconds\n", collect_interval);
    seq_printf(m, "Alloc Size      : %d bytes\n", alloc_size);
    seq_printf(m, "Total Records   : %lu\n", total_records);
    seq_printf(m, "Total Cached    : %lu KB\n", total_bytes / 1024);
    seq_printf(m, "Status          : COLLECTING\n");
    seq_printf(m, "======================================\n");
    return 0;
}

static int hwmon_proc_open(struct inode *inode, struct file *file)
{
    return single_open(file, hwmon_proc_show, NULL);
}

/*
 * 兼容 Linux 5.6 以下内核:
 *   5.6+ 使用 struct proc_ops
 *   5.6 以下使用 struct file_operations
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
static const struct proc_ops hwmon_proc_ops = {
    .proc_open    = hwmon_proc_open,
    .proc_read    = seq_read,
    .proc_lseek   = seq_lseek,
    .proc_release = single_release,
};
#else
static const struct file_operations hwmon_proc_ops = {
    .owner   = THIS_MODULE,
    .open    = hwmon_proc_open,
    .read    = seq_read,
    .llseek  = seq_lseek,
    .release = single_release,
};
#endif

/*
 * 核心采集函数
 * 已知缺陷: 历史数据只追加不清理，长期运行导致内核内存持续增长
 */
static void do_collect(struct work_struct *work)
{
    struct sensor_record *rec;

    rec = kmalloc(sizeof(*rec), GFP_KERNEL);
    if (!rec) {
        printk(KERN_WARNING "[hwmon_collector] record alloc failed, retrying...\n");
        goto reschedule;
    }

    rec->timestamp = jiffies;
    rec->seq_no = total_records + 1;
    rec->data_len = alloc_size;

    /* 分配传感器数据缓冲区 */
    rec->data_buf = kmalloc(alloc_size, GFP_KERNEL);

    /* 填充传感器采集数据 */
    memset(rec->data_buf, 0xAA, alloc_size);

    list_add_tail(&rec->list, &record_list);
    total_records++;
    total_bytes += alloc_size + sizeof(*rec);

    if (total_records % 20 == 0) {
        printk(KERN_INFO "[hwmon_collector] collecting | records: %lu | cached: %lu KB\n",
               total_records, total_bytes / 1024);
    }

reschedule:
    queue_delayed_work(collector_wq, &collector_work,
                       msecs_to_jiffies(collect_interval * 1000));
}

static int __init hwmon_collector_init(void)
{
    printk(KERN_INFO "[hwmon_collector] loading driver...\n");
    printk(KERN_INFO "[hwmon_collector] params: interval=%ds, alloc=%d bytes\n",
           collect_interval, alloc_size);

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
    proc_entry = proc_create("hwmon_collector", 0444, NULL, &hwmon_proc_ops);
#else
    proc_entry = proc_create("hwmon_collector", 0444, NULL, &hwmon_proc_ops);
#endif
    if (!proc_entry) {
        printk(KERN_ERR "[hwmon_collector] failed to create /proc entry\n");
        return -ENOMEM;
    }

    collector_wq = create_singlethread_workqueue("hwmon_wq");
    if (!collector_wq) {
        proc_remove(proc_entry);
        return -ENOMEM;
    }

    INIT_DELAYED_WORK(&collector_work, do_collect);
    queue_delayed_work(collector_wq, &collector_work,
                       msecs_to_jiffies(collect_interval * 1000));

    printk(KERN_INFO "[hwmon_collector] driver loaded, collecting sensor data\n");
    return 0;
}

static void __exit hwmon_collector_exit(void)
{
    struct sensor_record *rec, *tmp;

    cancel_delayed_work_sync(&collector_work);
    destroy_workqueue(collector_wq);

    list_for_each_entry_safe(rec, tmp, &record_list, list) {
        list_del(&rec->list);
        kfree(rec->data_buf);
        kfree(rec);
    }

    proc_remove(proc_entry);
    printk(KERN_INFO "[hwmon_collector] driver unloaded, cleaned %lu records\n", total_records);
}

module_init(hwmon_collector_init);
module_exit(hwmon_collector_exit);
