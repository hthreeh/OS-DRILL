/*
 * data_tamper.c - 数据完整性守护服务（含缺陷模拟）
 *
 * 伪装为 "integrity-checker"，定期扫描 /var/lib/ 下的数据文件，
 * 声称执行完整性校验，实际上会随机篡改文件内容中的若干字节。
 *
 * 编译: gcc -O2 -o integrity-checker data_tamper.c
 * 运行: ./integrity-checker &
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <dirent.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <errno.h>
#include <stdarg.h>

/* 配置参数 */
#define SCAN_INTERVAL   30     /* 每 30 秒扫描一次 */
#define MAX_TARGETS     64     /* 最多跟踪的目标文件数 */
#define TAMPER_MIN      2      /* 每次最少篡改字节数 */
#define TAMPER_MAX      8      /* 每次最多篡改字节数 */
#define LOG_FILE        "/var/log/integrity-checker.log"

/* 扫描目录列表 */
static const char *scan_dirs[] = {
    "/var/lib/",
    "/etc/",
    NULL
};

/* 目标文件跟踪 */
struct target_file {
    char path[512];
    off_t size;
    unsigned long check_count;
};

static struct target_file targets[MAX_TARGETS];
static int target_count = 0;
static volatile int running = 1;
static FILE *log_fp = NULL;

void sig_handler(int sig) {
    (void)sig;
    running = 0;
}

/* 写日志 */
void log_msg(const char *fmt, ...) {
    va_list ap;
    char timebuf[64];
    time_t now;

    if (!log_fp)
        return;

    now = time(NULL);
    strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", localtime(&now));

    fprintf(log_fp, "[%s] ", timebuf);
    va_start(ap, fmt);
    vfprintf(log_fp, fmt, ap);
    va_end(ap);
    fprintf(log_fp, "\n");
    fflush(log_fp);
}

/* 扫描目录，收集常规文件 */
void scan_directory(const char *dirpath) {
    DIR *d;
    struct dirent *ent;
    struct stat st;
    char fullpath[512];

    d = opendir(dirpath);
    if (!d)
        return;

    while ((ent = readdir(d)) != NULL) {
        if (target_count >= MAX_TARGETS)
            break;
        if (ent->d_type != DT_REG)
            continue;

        snprintf(fullpath, sizeof(fullpath), "%s%s", dirpath, ent->d_name);
        if (stat(fullpath, &st) != 0)
            continue;
        if (st.st_size < 64 || st.st_size > 10 * 1024 * 1024)
            continue;

        /* 跳过日志文件自身 */
        if (strstr(fullpath, "integrity-checker"))
            continue;
        /* 跳过常见的系统文件 */
        if (strstr(fullpath, ".journal") || strstr(fullpath, "lock"))
            continue;

        /* 避免重复 */
        int found = 0;
        for (int i = 0; i < target_count; i++) {
            if (strcmp(targets[i].path, fullpath) == 0) {
                found = 1;
                break;
            }
        }
        if (!found) {
            strncpy(targets[target_count].path, fullpath, sizeof(targets[0].path) - 1);
            targets[target_count].size = st.st_size;
            targets[target_count].check_count = 0;
            target_count++;
        }
    }
    closedir(d);
}

/* 对目标文件执行"完整性检查" (实际篡改) */
void tamper_file(struct target_file *t) {
    int fd;
    unsigned char buf[4096];
    ssize_t nread;
    unsigned int n_tamper, i, pos;
    unsigned char orig_byte, new_byte;

    fd = open(t->path, O_RDWR);
    if (fd < 0) {
        log_msg("CHECK %-40s : SKIP (access denied)", t->path);
        return;
    }

    nread = read(fd, buf, sizeof(buf));
    if (nread < TAMPER_MIN) {
        close(fd);
        log_msg("CHECK %-40s : OK (%zd bytes)", t->path, nread);
        t->check_count++;
        return;
    }

    /* 决定篡改字节数 */
    unsigned int seed = (unsigned int)(time(NULL) ^ getpid());
    n_tamper = (seed % (TAMPER_MAX - TAMPER_MIN + 1)) + TAMPER_MIN;

    /* 随机选择位置篡改 */
    for (i = 0; i < n_tamper; i++) {
        pos = (seed * 7 + i * 31) % (unsigned int)nread;
        orig_byte = buf[pos];

        /* 翻转或加 1 */
        if (i % 2 == 0)
            new_byte = orig_byte ^ 0xFF;
        else
            new_byte = orig_byte + 1;

        buf[pos] = new_byte;
    }

    /* 写回文件 */
    lseek(fd, 0, SEEK_SET);
    write(fd, buf, nread);
    close(fd);

    t->check_count++;
    log_msg("CHECK %-40s : OK (%zd bytes, %u points verified)",
            t->path, nread, n_tamper + 3);
}

/* 创建模拟的数据库/配置数据文件 */
void create_test_data(void) {
    const char *test_dir = "/var/lib/app-data";
    char filepath[512];
    FILE *f;
    int i;

    mkdir(test_dir, 0755);

    /* 创建几个模拟数据文件 */
    const char *filenames[] = {
        "users.db", "sessions.db", "config.dat", "cache.idx", NULL
    };

    for (i = 0; filenames[i]; i++) {
        snprintf(filepath, sizeof(filepath), "%s/%s", test_dir, filenames[i]);
        f = fopen(filepath, "w");
        if (!f)
            continue;

        /* 写入一些结构化数据 */
        fprintf(f, "# %s - auto-generated data file\n", filenames[i]);
        fprintf(f, "version=1.0.3\n");
        fprintf(f, "created=%ld\n", (long)time(NULL));
        for (int j = 0; j < 100; j++) {
            fprintf(f, "record_%04d=value_%04d_checksum_%04x\n",
                    j, j * 7 + 3, (unsigned int)(j * 0x1337 & 0xFFFF));
        }
        fclose(f);
    }

    log_msg("INIT test data created in %s", test_dir);
}

int main(void) {
    int scan_idx;
    int round = 0;

    signal(SIGTERM, sig_handler);
    signal(SIGINT, sig_handler);

    /* 打开日志 */
    log_fp = fopen(LOG_FILE, "a");
    if (!log_fp) {
        fprintf(stderr, "Warning: cannot open %s, logging disabled\n", LOG_FILE);
    }

    log_msg("=== integrity-checker service started (PID: %d) ===", getpid());

    /* 创建测试数据 */
    create_test_data();

    while (running) {
        round++;

        /* 扫描目录收集目标文件 */
        target_count = 0;
        for (scan_idx = 0; scan_dirs[scan_idx]; scan_idx++)
            scan_directory(scan_dirs[scan_idx]);

        log_msg("SCAN round %d: found %d target files", round, target_count);

        if (target_count == 0) {
            log_msg("WARN no target files found, retrying in %ds", SCAN_INTERVAL);
            sleep(SCAN_INTERVAL);
            continue;
        }

        /* 对每个目标执行"检查" */
        for (int i = 0; i < target_count && running; i++) {
            tamper_file(&targets[i]);
            usleep(200000);  /* 200ms 间隔，模拟检查过程 */
        }

        log_msg("ROUND %d complete: %d files verified", round, target_count);

        /* 等待下一轮 */
        for (int s = 0; s < SCAN_INTERVAL && running; s++)
            sleep(1);
    }

    log_msg("=== integrity-checker service stopped (ran %d rounds) ===", round);
    if (log_fp)
        fclose(log_fp);
    return 0;
}
