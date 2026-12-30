/****************************************************************************
 * examples/loadgen/loadgen_main.c
 *
 * 模拟负载发生器：给调度/并发实验制造可控的系统负载。
 *
 * 观察对象：显示通路（lcdbench）在 CPU 竞争或内存/DMA 带宽竞争下
 * 的帧耗时与 P95 变化。典型用法（NSH）：
 *
 *   nsh> loadgen -m 1 -t 60 -p 120 &
 *   nsh> lcdbench -t 60
 *
 * 参数：
 *   -m 模式   0=纯计算循环；1=大块 memcpy 带宽压力（默认）
 *   -t 秒数   运行时长，默认 30；0 表示一直跑
 *   -d 占空比 每 10ms 周期忙 d%%、睡其余，默认 100（全忙）
 *   -p 优先级 负载任务优先级，默认不改动
 *   -a 掩码   SMP 下绑定 CPU（1=核0，2=核1，3=双核均可）
 *
 * 输出：完成的"工作单元"计数，便于在报告里量化负载强度。
 *
 * AI-assisted: 调整参数校验、计时和统计，需结合实机验收。
 ****************************************************************************/

#include <nuttx/config.h>

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <malloc.h>
#include <sched.h>
#include <time.h>

#define LOADGEN_MEMSIZE   (256 * 1024)   /* 大于片内 cache，压到 PSRAM 总线 */
#define LOADGEN_PERIOD_US 10000          /* 占空比周期：10ms */

static int64_t us_now(void)
{
#if defined(CONFIG_ESP32S3_RT_TIMER) && defined(CONFIG_BUILD_FLAT)
  /* The EYE defconfig uses a 10 ms system tick. Use its hardware timer. */
  extern uint64_t esp32s3_rt_timer_time_us(void);
  return esp32s3_rt_timer_time_us();
#else
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000L + ts.tv_nsec / 1000L;
#endif
}

/* 与 lcdbench 相同：设置失败只警告不退出 */
static void apply_sched(int prio, int cpumask)
{
  if (prio > 0)
    {
      struct sched_param sp = {0};

      sp.sched_priority = prio;
      if (sched_setparam(getpid(), &sp) < 0)
        {
          printf("loadgen: 警告：设置优先级 %d 失败: %d\n", prio, errno);
        }
      else
        {
          printf("loadgen: 任务优先级已设为 %d\n", prio);
        }
    }

#ifdef CONFIG_SMP
  if (cpumask > 0)
    {
      cpu_set_t set;
      int i;

      CPU_ZERO(&set);
      for (i = 0; i < CONFIG_SMP_NCPUS; i++)
        {
          if (cpumask & (1 << i))
            {
              CPU_SET(i, &set);
            }
        }

      if (sched_setaffinity(getpid(), sizeof(set), &set) < 0)
        {
          printf("loadgen: 警告：设置亲和性 0x%x 失败: %d\n",
                 cpumask, errno);
        }
      else
        {
          printf("loadgen: CPU 亲和性已设为 0x%x\n", cpumask);
        }
    }
#else
  if (cpumask > 0)
    {
      printf("loadgen: 警告：内核未开 CONFIG_SMP，-a 无效\n");
    }
#endif
}

int main(int argc, char *argv[])
{
  int mode = 1;
  int seconds = 30;
  int duty = 100;
  int prio = 0;
  int cpumask = 0;
  int i;

  uint8_t *src = NULL;
  uint8_t *dst = NULL;
  int64_t start;
  int64_t deadline;
  long busy_us;
  unsigned long units = 0;
  volatile uint32_t acc = 0;

  setvbuf(stdout, NULL, _IONBF, 0);

  for (i = 1; i < argc; i += 2)
    {
      const char *option = argv[i];
      char *end;
      long value;
      if (!strcmp(option, "-h"))
        {
          puts("loadgen [-m 0|1] [-t 0..3600] [-d 1..100] [-p 1..254] [-a 1..3]");
          return 0;
        }

      if (i + 1 >= argc || !argv[i + 1][0])
        goto invalid;
      value = strtol(argv[i + 1], &end, 10);
      if (*end)
        goto invalid;
      if (!strcmp(option, "-m") && value >= 0 && value <= 1)
        {
          mode = value;
          continue;
        }
      if (!strcmp(option, "-t") && value >= 0 && value <= 3600)
        {
          seconds = value;
          continue;
        }
      if (!strcmp(option, "-d") && value >= 1 && value <= 100)
        {
          duty = value;
          continue;
        }
      if (!strcmp(option, "-p") && value >= 1 && value <= 254)
        {
          prio = value;
          continue;
        }
      if (!strcmp(option, "-a") && value >= 1 && value <= 3)
        {
          cpumask = value;
          continue;
        }
invalid:
      puts("loadgen [-m 0|1] [-t 0..3600] [-d 1..100] [-p 1..254] [-a 1..3]");
      return 2;
    }

  if (prio > 0 || cpumask > 0)
    {
      apply_sched(prio, cpumask);
    }

  if (mode == 1)
    {
      /* 带宽压力：两个 64 字节对齐的堆缓冲来回 memcpy */

      src = memalign(64, LOADGEN_MEMSIZE);
      dst = memalign(64, LOADGEN_MEMSIZE);
      if (src == NULL || dst == NULL)
        {
          printf("loadgen: 分配 %d 字节失败\n", LOADGEN_MEMSIZE);
          free(src);
          free(dst);
          return 1;
        }

      memset(src, 0xa5, LOADGEN_MEMSIZE);
    }

  printf("loadgen: 模式=%s 时长=%ds 占空比=%d%%\n",
         mode == 0 ? "compute" : "memcpy", seconds, duty);

  start = us_now();
  deadline = seconds > 0 ? start + (int64_t)seconds * 1000000L : 0;
  busy_us = LOADGEN_PERIOD_US * duty / 100;

  while (deadline == 0 || us_now() < deadline)
    {
      int64_t period_start = us_now();

      do
        {
          if (mode == 0)
            {
              for (int j = 0; j < 1000; j++)
                acc += (uint32_t)j * 2654435761u;
            }
          else
            {
              /* Preserve every block copy even under full optimization. */
              memcpy(dst, src, LOADGEN_MEMSIZE);
              __asm__ volatile ("" : : "r"(dst) : "memory");
              acc += dst[units % LOADGEN_MEMSIZE];
            }

          units++;
        }
      while (us_now() - period_start < busy_us &&
             (!deadline || us_now() < deadline));

      int64_t left = LOADGEN_PERIOD_US - (us_now() - period_start);
      if (duty < 100 && left > 0)
        usleep(left);
    }

  printf("loadgen: 结束，完成工作单元 %lu 个（acc=%lu，防优化）\n",
         units, (unsigned long)acc);

  free(src);
  free(dst);
  return 0;
}
