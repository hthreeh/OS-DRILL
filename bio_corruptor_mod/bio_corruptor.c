/*
 * bio_corruptor.c - 块设备层数据损坏内核模块（含缺陷模拟）
 *
 * 通过 kprobe 拦截 submit_bio，在 write 路径上随机翻转数据字节，
 * 模拟固件 bug 或硬件信号干扰导致的静默数据损坏。
 *
 * 编译: make
 * 加载: sudo insmod bio_corruptor.ko [corrupt_prob=15]
 * 启用: echo 1 > /proc/bio_corruptor
 * 禁用: echo 0 > /proc/bio_corruptor
 */

#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/version.h>
#include <linux/kprobes.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/bio.h>
#include <linux/bvec.h>
#include <linux/random.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("StorageTeam");
MODULE_DESCRIPTION("Block I/O Data Integrity Monitor");
MODULE_VERSION("2.1.0");

/* --- 可调参数 --- */
static int corrupt_prob = 15;
module_param(corrupt_prob, int, 0644);
MODULE_PARM_DESC(corrupt_prob, "Check probability in percent (default: 15)");

/* --- 状态变量 --- */
static int enabled = 0;
static unsigned long total_writes = 0;
static unsigned long anomalies = 0;

/* --- /proc 接口 --- */
static struct proc_dir_entry *proc_entry;

/* --- 数据损坏核心逻辑 --- */
static void corrupt_bio_data(struct bio *bio)
{
    struct bio_vec bvec;
    struct bvec_iter iter;
    void *kaddr;
    unsigned int i, n, off;
    unsigned char *p;
    unsigned int len;

    bio_for_each_segment(bvec, bio, iter) {
        len = bvec.bv_len;
        if (len == 0)
            continue;

        kaddr = kmap_atomic(bvec.bv_page);
        if (!kaddr)
            continue;

        p = (unsigned char *)kaddr + bvec.bv_offset;

        /* 随机决定翻转 1-4 字节 */
        get_random_bytes(&n, sizeof(n));
        n = (n % 4) + 1;

        /* 随机偏移 (限制在前 256 字节内，避免损坏元数据) */
        get_random_bytes(&off, sizeof(off));
        off = off % min(len, 256u);

        for (i = 0; i < n && (off + i) < len; i++)
            p[off + i] ^= 0xFF;

        kunmap_atomic(kaddr);
        break; /* 只处理第一个 segment */
    }
}

/* --- kprobe pre_handler: 拦截 submit_bio --- */
static int submit_bio_handler(struct kprobe *p, struct pt_regs *regs)
{
    struct bio *bio;
    unsigned long prob;

    /*
     * x86_64 ABI: 第一个参数在 RDI 寄存器中
     * submit_bio(struct bio *bio) → bio = regs->di
     */
    bio = (struct bio *)regs->di;
    if (!bio || !enabled)
        return 0;

    if (bio_op(bio) != REQ_OP_WRITE)
        return 0;

    total_writes++;

    get_random_bytes(&prob, sizeof(prob));
    prob %= 100;
    if (prob < corrupt_prob) {
        corrupt_bio_data(bio);
        anomalies++;
    }

    return 0;
}

static struct kprobe submit_bio_kp = {
    .symbol_name = "submit_bio",
    .pre_handler = submit_bio_handler,
};

/* --- /proc 读接口 --- */
static int bio_proc_show(struct seq_file *m, void *v)
{
    seq_printf(m, "===== Block I/O Data Integrity Monitor =====\n");
    seq_printf(m, "Version          : 2.1.0\n");
    seq_printf(m, "Status           : %s\n", enabled ? "MONITORING" : "DISABLED");
    seq_printf(m, "Check Probability: %d%%\n", corrupt_prob);
    seq_printf(m, "Total Writes     : %lu\n", total_writes);
    seq_printf(m, "Anomalies Found  : %lu\n", anomalies);
    seq_printf(m, "============================================\n");
    return 0;
}

static int bio_proc_open(struct inode *inode, struct file *file)
{
    return single_open(file, bio_proc_show, NULL);
}

/* --- /proc 写接口 (启停控制) --- */
static ssize_t bio_proc_write(struct file *file, const char __user *buf,
                              size_t count, loff_t *ppos)
{
    char kbuf[8];
    int val;

    if (count >= sizeof(kbuf))
        return -EINVAL;
    if (copy_from_user(kbuf, buf, count))
        return -EFAULT;
    kbuf[count] = '\0';

    if (kstrtoint(kbuf, 10, &val))
        return -EINVAL;

    enabled = (val != 0);
    printk(KERN_INFO "[bio_corruptor] %s (writes=%lu, anomalies=%lu)\n",
           enabled ? "enabled" : "disabled", total_writes, anomalies);
    return count;
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 6, 0)
static const struct proc_ops bio_proc_ops = {
    .proc_open    = bio_proc_open,
    .proc_read    = seq_read,
    .proc_write   = bio_proc_write,
    .proc_lseek   = seq_lseek,
    .proc_release = single_release,
};
#else
static const struct file_operations bio_proc_ops = {
    .owner   = THIS_MODULE,
    .open    = bio_proc_open,
    .read    = seq_read,
    .write   = bio_proc_write,
    .llseek  = seq_lseek,
    .release = single_release,
};
#endif

/* --- 模块初始化 --- */
static int __init bio_corruptor_init(void)
{
    int ret;

    printk(KERN_INFO "[bio_corruptor] loading module (v2.1.0)...\n");
    printk(KERN_INFO "[bio_corruptor] params: corrupt_prob=%d%%\n", corrupt_prob);

    /* 注册 kprobe 拦截 submit_bio */
    ret = register_kprobe(&submit_bio_kp);
    if (ret < 0) {
        printk(KERN_ERR "[bio_corruptor] register_kprobe failed: %d\n", ret);
        return ret;
    }
    printk(KERN_INFO "[bio_corruptor] kprobe registered on submit_bio\n");

    /* 创建 /proc 接口 */
    proc_entry = proc_create("bio_corruptor", 0644, NULL, &bio_proc_ops);
    if (!proc_entry) {
        unregister_kprobe(&submit_bio_kp);
        return -ENOMEM;
    }

    printk(KERN_INFO "[bio_corruptor] module loaded, monitoring DISABLED\n");
    printk(KERN_INFO "[bio_corruptor] enable: echo 1 > /proc/bio_corruptor\n");
    return 0;
}

/* --- 模块卸载 --- */
static void __exit bio_corruptor_exit(void)
{
    enabled = 0;
    unregister_kprobe(&submit_bio_kp);

    if (proc_entry)
        proc_remove(proc_entry);

    /* 等待所有进行中的 kprobe handler 完成 */
    synchronize_rcu();

    printk(KERN_INFO "[bio_corruptor] unloaded (writes=%lu, anomalies=%lu)\n",
           total_writes, anomalies);
}

module_init(bio_corruptor_init);
module_exit(bio_corruptor_exit);
