/*
 * mem_leak_service.c - 模拟业务服务缓慢内存泄漏
 * 
 * 伪装为 "session-cache-service"，模拟一个不断缓存用户会话
 * 但没有清理/淘汰机制的业务模块。
 * 
 * 编译: gcc -O2 -o session-cache-service mem_leak_service.c
 * 运行: ./session-cache-service &
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <signal.h>
#include <sys/sysinfo.h>

/* 配置参数 */
#define CHUNK_SIZE      (128 * 1024 * 1024)  /* 每次泄漏 128MB (适配 500GB 大内存服务器) */
#define LEAK_INTERVAL   2                    /* 每 2 秒泄漏一次 */
#define LOG_INTERVAL    5                    /* 每 5 次泄漏打印一次日志 */

/* 模拟 session 链表节点 - 只 malloc 不 free */
struct session_node {
    struct session_node *next;
    size_t data_len;
    char *data;                 /* 数据单独分配在堆上 */
};

static struct session_node *session_head = NULL;
static int session_count = 0;
static volatile int running = 1;

void sig_handler(int sig) {
    (void)sig;
    running = 0;
}

void print_meminfo(void) {
    struct sysinfo si;
    if (sysinfo(&si) == 0) {
        unsigned long free_mb = (si.freeram * si.mem_unit) / (1024 * 1024);
        unsigned long total_mb = (si.totalram * si.mem_unit) / (1024 * 1024);
        printf("  [meminfo] 总内存: %lu MB, 空闲: %lu MB, 使用率: %.1f%%\n",
               total_mb, free_mb,
               (1.0 - (double)free_mb / total_mb) * 100.0);
    }
}

int main(void) {
    time_t now;
    char timebuf[64];

    signal(SIGTERM, sig_handler);
    signal(SIGINT, sig_handler);

    /* 降低 OOM Killer 优先级，防止在内核模块触发 Panic 前被提前杀掉 */
    FILE *oom_f = fopen("/proc/self/oom_score_adj", "w");
    if (oom_f) {
        fprintf(oom_f, "-1000");
        fclose(oom_f);
    }

    now = time(NULL);
    strftime(timebuf, sizeof(timebuf), "%Y-%m-%d %H:%M:%S", localtime(&now));
    printf("[%s] session-cache-service 启动 (PID: %d)\n", timebuf, getpid());
    printf("[%s] 开始接收并缓存用户会话...\n", timebuf);

    while (running) {
        /* 分配链表节点 */
        struct session_node *node = (struct session_node *)malloc(sizeof(struct session_node));
        if (node == NULL) {
            fprintf(stderr, "[FATAL] 节点分配失败!\n");
            break;
        }

        /* 分配数据缓冲区 */
        node->data = (char *)malloc(CHUNK_SIZE);
        if (node->data == NULL) {
            fprintf(stderr, "[FATAL] 数据缓冲区分配失败!\n");
            free(node);
            break;
        }

        /* memset 触发缺页中断，占用物理内存(RSS) */
        memset(node->data, 'S', CHUNK_SIZE);
        node->data_len = CHUNK_SIZE;
        node->next = session_head;
        session_head = node;
        session_count++;

        /* 周期性打印业务日志 - 伪装成正常业务 */
        if (session_count % LOG_INTERVAL == 0) {
            now = time(NULL);
            strftime(timebuf, sizeof(timebuf), "%H:%M:%S", localtime(&now));
            printf("[%s] 业务正常 | 活跃会话: %d | 缓存占用: ~%d MB\n",
                   timebuf, session_count, session_count * (int)(CHUNK_SIZE / (1024 * 1024)));
            print_meminfo();
        }

        sleep(LEAK_INTERVAL);
    }

    printf("[EXIT] session-cache-service 退出，累计泄漏: %d MB\n",
           session_count * (int)(CHUNK_SIZE / (1024 * 1024)));
    return 1;
}
