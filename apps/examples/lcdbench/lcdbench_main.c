/****************************************************************************
 * apps/examples/lcdbench/lcdbench_main.c
 *
 * 显示通路测量：给驱动改造做前后对比用。
 *
 * 常规与压测走同步 PUTAREA，吞吐模式在支持时使用显式异步提交。
 *   LCDDEVIO_GETVIDEOINFO  取分辨率
 *   LCDDEVIO_GETPLANEINFO  取色深
 *   LCDDEVIO_PUTAREA       整屏刷入一帧
 *
 * 用法：
 *   lcdbench            五类图案各刷 30 次，报平均/中位/P95/最小/最大与带宽
 *   lcdbench -r 60      指定每类图案的次数
 *   lcdbench -s 120     连续刷屏压测 120 秒：成功/失败次数、平均帧耗时、最长间隔
 *   lcdbench -t 30      乒乓吞吐模式 30 秒：双缓冲交替"填充+提交"，
 *                       分开统计填充耗时与 提交耗时，用于
 *                       验证异步发送（LCD_ST7789_ASYNC）的重叠收益
 *   lcdbench -p 150     以指定优先级运行（调度实验）
 *   lcdbench -a 1       SMP 下绑定到 CPU 掩码（1=核0，2=核1，3=双核均可）
 *
 * 图案选纯色、棋盘格、方向标记三类，因为这三类最能暴露
 * 通道错误（颜色错）、行列错误（棋盘格错位）、方向错误（上下左右翻转）。
 *
 * AI-assisted: 调整参数校验、计时和统计，需结合实机验收。
 ****************************************************************************/

#include <nuttx/config.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
#include <sys/ioctl.h>
#include <malloc.h>
#include <sched.h>

#include <nuttx/lcd/st7789_async.h>
#include <nuttx/video/fb.h>

#define LCDBENCH_DEV      "/dev/lcd0"
#define LCDBENCH_ROUNDS   30
#define LCDBENCH_MAXSAVE  240      /* 统计样本上限 */

/* RGB565 常用色 */
#define C_RED    0xF800
#define C_GREEN  0x07E0
#define C_BLUE   0x001F
#define C_WHITE  0xFFFF
#define C_BLACK  0x0000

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

static void fill_color(uint16_t *buf, size_t npix, uint16_t color)
{
  size_t i;

  for (i = 0; i < npix; i++)
    {
      buf[i] = color;
    }
}

static void fill_checker(uint16_t *buf, int w, int h, int tile)
{
  int x;
  int y;

  for (y = 0; y < h; y++)
    {
      for (x = 0; x < w; x++)
        {
          int on = ((x / tile) + (y / tile)) & 1;
          buf[y * w + x] = on ? C_WHITE : C_BLACK;
        }
    }
}

/* 画一个指向左上角的三角形 + 左下角横条，用来判断行列与方向 */
static void fill_marker(uint16_t *buf, int w, int h)
{
  int x;
  int y;

  fill_color(buf, (size_t)w * h, C_BLACK);

  for (y = 0; y < h / 2; y++)
    {
      for (x = 0; x <= y * w / (h / 2); x++)
        {
          buf[y * w + x] = C_GREEN;
        }
    }

  for (y = 0; y < 4; y++)
    {
      for (x = 0; x < w / 4; x++)
        {
          buf[(h - 8 + y) * w + x] = C_RED;
        }
    }
}

static int cmp_long(const void *a, const void *b)
{
  long x = *(const long *)a;
  long y = *(const long *)b;

  return (x > y) - (x < y);
}

/* 输出一组样本的统计：平均、中位、P95、最小、最大、带宽 */
static void report_stats(const char *name, long *s, int n, size_t frame_bytes)
{
  int64_t sum = 0;
  long p50;
  long p95;
  double avg;
  int i;

  if (n <= 0)
    {
      printf("  %-10s 无有效样本\n", name);
      return;
    }

  qsort(s, n, sizeof(long), cmp_long);

  for (i = 0; i < n; i++)
    {
      sum += s[i];
    }

  avg = (double)sum / n;
  p50 = (s[(n - 1) / 2] + s[n / 2]) / 2;
  p95 = s[(n * 95 + 99) / 100 - 1];

  printf("  %-10s 平均 %8.1f us  中位 %7ld  P95 %7ld  最小 %7ld  最大 %7ld  带宽 %6.2f MB/s\n",
         name, (double)avg, p50, p95, s[0], s[n - 1],
         avg > 0 ? ((double)frame_bytes / (double)avg) : 0.0);
}

/* 常规模式：每个图案刷 rounds 次 */
static int run_pattern(int fd, const char *name, uint16_t *buf,
                        struct lcddev_area_s *area, size_t frame_bytes,
                        int rounds)
{
  long samples[LCDBENCH_MAXSAVE];
  int n = 0;
  int i;
  int ret;

  area->data = (uint8_t *)buf;

  for (i = 0; i < rounds && i < LCDBENCH_MAXSAVE; i++)
    {
      int64_t t0 = us_now();
      long d;

      ret = ioctl(fd, LCDDEVIO_PUTAREA, (unsigned long)area);
      d = us_now() - t0;

      if (ret < 0)
        {
          printf("  %-10s 第 %d 次失败: %d\n", name, i, errno);
          continue;
        }

      samples[n++] = d;
    }

  report_stats(name, samples, n, frame_bytes);
  return n != rounds;
}

/* 压测模式：连续刷 seconds 秒，统计成功/失败与最长间隔 */
static int run_soak(int fd, uint16_t *buf, struct lcddev_area_s *area,
                     size_t frame_bytes, int seconds)
{
  int64_t start;
  int64_t now;
  int64_t last;
  long maxgap = 0;
  long frames = 0;
  long fails = 0;
  int ret;

  printf("\n  压测 %d 秒（每 100 帧报一次进度）…\n", seconds);
  area->data = (uint8_t *)buf;
  fill_checker(buf, area->col_end + 1, area->row_end + 1, 16);

  start = us_now();
  last = start;

  for (;;)
    {
      ret = ioctl(fd, LCDDEVIO_PUTAREA, (unsigned long)area);
      if (ret < 0)
        {
          fails++;
          printf("lcdbench soak errno=%d\n", errno);
        }

      now = us_now();
      if (now - last > maxgap)
        {
          maxgap = now - last;
        }

      last = now;
      frames++;

      if ((frames % 100) == 0)
        {
          printf("    %3ld 秒: 已刷 %ld 帧, 失败 %ld, 最长间隔 %ld us\n",
                 (long)((now - start) / 1000000L), frames, fails, maxgap);
        }

      if (fails || now - start >= (int64_t)seconds * 1000000L)
        {
          break;
        }
    }

  now = us_now();
  if (now <= start)
    return 1;
  printf("\n  压测结果：\n");
  printf("    总时长    : %.1f 秒\n", (double)(now - start) / 1000000.0);
  printf("    总帧数    : %ld\n", frames);
  printf("    失败次数  : %ld\n", fails);
  printf("    平均帧耗时: %.1f us\n", (double)(now - start) / (double)frames);
  printf("    最长间隔  : %ld us\n", maxgap);
  printf("    折算带宽  : %.2f MB/s\n",
         (double)frame_bytes * (frames - fails) /
         (double)(now - start));
  return fails != 0;
}

/* 调度属性：优先级与（SMP 下的）CPU 亲和性。
 * 调度实验用：同一条显示通路，只改任务属性，观察帧耗时与 P95 的变化。
 * 设置失败只警告不退出，保证在没有对应配置的内核上也能跑。
 */
static void apply_sched(int prio, int cpumask)
{
  if (prio > 0)
    {
      struct sched_param sp = {0};

      sp.sched_priority = prio;
      if (sched_setparam(getpid(), &sp) < 0)
        {
          printf("  警告：设置优先级 %d 失败: %d\n", prio, errno);
        }
      else
        {
          printf("  任务优先级已设为 %d\n", prio);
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
          printf("  警告：设置 CPU 亲和性 0x%x 失败: %d\n", cpumask, errno);
        }
      else
        {
          printf("  CPU 亲和性已设为 0x%x\n", cpumask);
        }
    }
#else
  if (cpumask > 0)
    {
      printf("  警告：内核未开 CONFIG_SMP，-a 参数无效\n");
    }
#endif
}

/* Submit time includes back pressure. Throughput includes the final drain. */
static int run_throughput(int fd, uint16_t *buf0, uint16_t *buf1,
                           struct lcddev_area_s *area, size_t frame_bytes,
                           int seconds)
{
  uint16_t *bufs[2];
  long frames = 0;
  long fails = 0;
  int64_t fill_total = 0;
  int64_t ioctl_total = 0;
  long ioctl_max = 0;
  int64_t start;
  int64_t now;
  int cur = 0;
  int ret;

  bufs[0] = buf0;
  bufs[1] = buf1;

  printf("\n  乒乓吞吐 %d 秒：双缓冲交替填充+提交（每 200 帧报进度）…\n",
         seconds);

  start = us_now();

  for (;;)
    {
      int64_t t0;
      int64_t t1;
      int64_t t2;

      t0 = us_now();
      fill_checker(bufs[cur], area->col_end + 1, area->row_end + 1,
                   (frames & 1) ? 8 : 16);
      t1 = us_now();

      area->data = (uint8_t *)bufs[cur];
#ifdef CONFIG_LCD_ST7789_ASYNC
      ret = ioctl(fd, ST7789IOC_SUBMIT, (unsigned long)area);
#else
      ret = ioctl(fd, LCDDEVIO_PUTAREA, (unsigned long)area);
#endif
      t2 = us_now();

      if (ret < 0)
        {
          printf("lcdbench submit errno=%d\n", errno);
          fails++;
        }

      fill_total += t1 - t0;
      ioctl_total += t2 - t1;
      if (t2 - t1 > ioctl_max)
        {
          ioctl_max = t2 - t1;
        }

      frames++;
      cur ^= 1;

      if ((frames % 200) == 0)
        {
          printf("    已刷 %ld 帧，失败 %ld\n", frames, fails);
        }

      now = us_now();
      if (fails || now - start >= (int64_t)seconds * 1000000L)
        {
          break;
        }
    }

#ifdef CONFIG_LCD_ST7789_ASYNC
  if (ioctl(fd, ST7789IOC_DRAIN, 0UL) < 0)
    {
      printf("lcdbench drain errno=%d\n", errno);
      return 1;
    }

  now = us_now();
  printf("  模式 async\n");
#else
  now = us_now();
  printf("  模式 sync\n");
#endif
  if (now <= start)
    {
      return 1;
    }

  printf("  吞吐结果：成功 %ld，失败 %ld\n", frames - fails, fails);
  printf("    实际帧率 %.2f fps，带宽 %.2f MB/s\n",
         (frames - fails) * 1e6 / (now - start),
         (double)frame_bytes * (frames - fails) / (now - start));
  printf("    平均填充 %.1f us，平均提交 %.1f us，最大提交 %ld us\n",
         (double)fill_total / frames, (double)ioctl_total / frames, ioctl_max);
  return fails != 0;
}

int main(int argc, char *argv[])
{
  struct fb_videoinfo_s vinfo;
  struct lcd_planeinfo_s pinfo;
  struct lcddev_area_s area;
  uint16_t *buf;
  uint16_t *buf2;
  size_t npix;
  size_t rowbytes;
  size_t frame_bytes;
  int failed = 0;
  int rounds = LCDBENCH_ROUNDS;
  int soak = 0;
  int throughput = 0;
  int prio = 0;
  int cpumask = 0;
  int fd;
  int xres;
  int yres;
  int ret;
  int i;

  setvbuf(stdout, NULL, _IONBF, 0);

  int selected = 0;
  for (i = 1; i < argc; i += 2)
    {
      const char *option = argv[i];
      char *end;
      long value;
      if (!strcmp(option, "-h"))
        {
          puts("lcdbench [-r 1..240 | -s 1..3600 | -t 1..3600] [-p 1..254] [-a 1..3]");
          return 0;
        }

      if (i + 1 >= argc || !argv[i + 1][0])
        goto invalid;
      value = strtol(argv[i + 1], &end, 10);
      if (*end)
        goto invalid;
      if (!strcmp(option, "-r") && value >= 1 && value <= 240)
        {
          if (selected++)
            goto invalid;
          rounds = value;
          continue;
        }
      if (!strcmp(option, "-s") && value >= 1 && value <= 3600)
        {
          if (selected++)
            goto invalid;
          soak = value;
          continue;
        }
      if (!strcmp(option, "-t") && value >= 1 && value <= 3600)
        {
          if (selected++)
            goto invalid;
          throughput = value;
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
      puts("lcdbench [-r 1..240 | -s 1..3600 | -t 1..3600] [-p 1..254] [-a 1..3]");
      return 2;
    }

  if (prio > 0 || cpumask > 0)
    {
      apply_sched(prio, cpumask);
    }

  fd = open(LCDBENCH_DEV, O_RDWR);
  if (fd < 0)
    {
      printf("lcdbench: 打不开 %s: %d\n", LCDBENCH_DEV, errno);
      return 1;
    }

  ret = ioctl(fd, LCDDEVIO_GETVIDEOINFO, (unsigned long)&vinfo);
  if (ret < 0)
    {
      printf("lcdbench: GETVIDEOINFO 失败: %d\n", errno);
      close(fd);
      return 1;
    }

  ret = ioctl(fd, LCDDEVIO_GETPLANEINFO, (unsigned long)&pinfo);
  if (ret < 0)
    {
      printf("lcdbench: GETPLANEINFO 失败: %d\n", errno);
      close(fd);
      return 1;
    }

  xres = vinfo.xres;
  yres = vinfo.yres;
  if (pinfo.bpp != 16 || vinfo.fmt != FB_FMT_RGB16_565 ||
      xres != 240 || yres != 240)
    {
      puts("lcdbench: requires 240x240 RGB565");
      close(fd);
      return 1;
    }

  rowbytes = (size_t)xres * (pinfo.bpp / 8);
  frame_bytes = rowbytes * yres;
  npix = (size_t)xres * yres;

  printf("\n===== 显示通路测量 =====\n");
  printf("  设备 %s  分辨率 %dx%d  色深 %d bpp  一帧 %lu 字节\n",
         LCDBENCH_DEV, xres, yres, pinfo.bpp, (unsigned long)frame_bytes);

  /* DMA 访问 PSRAM 缓冲时要求 64 字节对齐，测试缓冲按同样要求分配，
   * 否则测出来的可能不是"正常路径"的耗时。
   */

  buf = memalign(64, frame_bytes);
  if (buf == NULL)
    {
      printf("lcdbench: 分配 %lu 字节失败\n", (unsigned long)frame_bytes);
      close(fd);
      return 1;
    }

  memset(&area, 0, sizeof(area));
  area.row_start = 0;
  area.row_end   = yres - 1;
  area.col_start = 0;
  area.col_end   = xres - 1;
  area.stride    = rowbytes;

  if (throughput > 0)
    {
      /* 乒乓模式需要第二个帧缓冲，同样 64 字节对齐 */

      buf2 = memalign(64, frame_bytes);
      if (buf2 == NULL)
        {
          printf("lcdbench: 分配第二缓冲失败\n");
          free(buf);
          close(fd);
          return 1;
        }

      failed = run_throughput(fd, buf, buf2, &area, frame_bytes, throughput);
      free(buf2);
      free(buf);
      close(fd);
      printf("\nlcdbench: done\n");
      return failed;
    }

  if (soak > 0)
    {
      failed = run_soak(fd, buf, &area, frame_bytes, soak);
      free(buf);
      close(fd);
      printf("\nlcdbench: done\n");
      return failed;
    }

  printf("  每个图案跑 %d 次，取平均/中位/P95/最小/最大\n\n", rounds);

  fill_color(buf, npix, C_RED);
  failed |= run_pattern(fd, "纯红", buf, &area, frame_bytes, rounds);

  fill_color(buf, npix, C_GREEN);
  failed |= run_pattern(fd, "纯绿", buf, &area, frame_bytes, rounds);

  fill_color(buf, npix, C_BLUE);
  failed |= run_pattern(fd, "纯蓝", buf, &area, frame_bytes, rounds);

  fill_checker(buf, xres, yres, 16);
  failed |= run_pattern(fd, "棋盘格", buf, &area, frame_bytes, rounds);

  fill_marker(buf, xres, yres);
  failed |= run_pattern(fd, "方向标记", buf, &area, frame_bytes, rounds);

  free(buf);
  close(fd);

  printf("\n判据：\n");
  printf("  1) 纯红/纯绿/纯蓝 三个画面颜色正确，红蓝互换先查 BGR，颜色杂乱再查字节序\n");
  printf("  2) 棋盘格 16x16 对齐，无错位、无斜纹\n");
  printf("  3) 方向标记的三角形在左上角、红条在左下角；上下或左右翻转说明行列设置错\n");
  printf("  4) 对比要看 平均 与 P95 两个数：平均值掩盖抖动，P95 反映偶发卡顿\n");
  printf("  5) 压测模式（-s 秒数）单独跑一次，失败次数必须为 0\n");
  printf("\nlcdbench: done\n");
  return failed;
}
