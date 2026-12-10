/****************************************************************************
 * apps/examples/lcdbench/lcdbench_main.c
 *
 * 显示通路测量：给驱动改造做前后对比用。
 *
 * 不依赖任何驱动内部接口，只用 /dev/lcdN 的标准 ioctl：
 *   LCDDEVIO_GETVIDEOINFO  取分辨率
 *   LCDDEVIO_GETPLANEINFO  取色深
 *   LCDDEVIO_PUTAREA       整屏刷入一帧
 *
 * 三种用法：
 *   lcdbench            五类图案各刷 30 次，报平均/中位/P95/最小/最大与带宽
 *   lcdbench -r 60      指定每类图案的次数
 *   lcdbench -s 120     连续刷屏压测 120 秒：成功/失败次数、平均帧耗时、最长间隔
 *
 * 图案选纯色、棋盘格、方向标记三类，因为这三类最能暴露
 * 通道错误（颜色错）、行列错误（棋盘格错位）、方向错误（上下左右翻转）。
 *
 * AI-assisted: 初版由 AI 生成，已人工核对 ioctl 用法、结构与错误分支；
 *              分位统计与压测模式为第二天补充，同样经人工核对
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

#include <nuttx/lcd/lcd_dev.h>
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

static long us_now(void)
{
  struct timespec ts;

  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (long)ts.tv_sec * 1000000L + ts.tv_nsec / 1000L;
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
  long sum = 0;
  long p50;
  long p95;
  long avg;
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

  avg = sum / n;
  p50 = s[n / 2];
  p95 = s[(n * 95) / 100 >= n ? n - 1 : (n * 95) / 100];

  printf("  %-10s 平均 %8.1f us  中位 %7ld  P95 %7ld  最小 %7ld  最大 %7ld  带宽 %6.2f MB/s\n",
         name, (double)avg, p50, p95, s[0], s[n - 1],
         avg > 0 ? ((double)frame_bytes / (double)avg) : 0.0);
}

/* 常规模式：每个图案刷 rounds 次 */
static void run_pattern(int fd, const char *name, uint16_t *buf,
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
      long t0 = us_now();
      long d;

      ret = ioctl(fd, LCDDEVIO_PUTAREA, (unsigned long)area);
      d = us_now() - t0;

      if (ret < 0)
        {
          printf("  %-10s 第 %d 次失败: %d\n", name, i, ret);
          continue;
        }

      samples[n++] = d;
    }

  report_stats(name, samples, n, frame_bytes);
}

/* 压测模式：连续刷 seconds 秒，统计成功/失败与最长间隔 */
static void run_soak(int fd, uint16_t *buf, struct lcddev_area_s *area,
                     size_t frame_bytes, int seconds)
{
  long start;
  long now;
  long last;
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
                 (now - start) / 1000000L, frames, fails, maxgap);
        }

      if (now - start >= (long)seconds * 1000000L)
        {
          break;
        }
    }

  now = us_now();
  printf("\n  压测结果：\n");
  printf("    总时长    : %.1f 秒\n", (double)(now - start) / 1000000.0);
  printf("    总帧数    : %ld\n", frames);
  printf("    失败次数  : %ld\n", fails);
  printf("    平均帧耗时: %.1f us\n", (double)(now - start) / (double)frames);
  printf("    最长间隔  : %ld us\n", maxgap);
  printf("    折算带宽  : %.2f MB/s\n",
         (double)frame_bytes * 1000000.0 * (double)frames /
         (double)(now - start));
  printf("    判据：失败次数应为 0；最长间隔不应出现数量级跳变（超过平均值 10 倍即异常）\n");
}

int main(int argc, char *argv[])
{
  struct fb_videoinfo_s vinfo;
  struct lcd_planeinfo_s pinfo;
  struct lcddev_area_s area;
  uint16_t *buf;
  size_t npix;
  size_t rowbytes;
  size_t frame_bytes;
  int rounds = LCDBENCH_ROUNDS;
  int soak = 0;
  int fd;
  int xres;
  int yres;
  int ret;
  int i;

  setvbuf(stdout, NULL, _IONBF, 0);

  for (i = 1; i < argc; i++)
    {
      if (strcmp(argv[i], "-r") == 0 && i + 1 < argc)
        {
          rounds = atoi(argv[++i]);
        }
      else if (strcmp(argv[i], "-s") == 0 && i + 1 < argc)
        {
          soak = atoi(argv[++i]);
        }
      else if (strcmp(argv[i], "-h") == 0)
        {
          printf("用法: lcdbench [-r 次数] [-s 压测秒数]\n");
          return 0;
        }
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
      printf("lcdbench: GETVIDEOINFO 失败: %d\n", ret);
      close(fd);
      return 1;
    }

  ret = ioctl(fd, LCDDEVIO_GETPLANEINFO, (unsigned long)&pinfo);
  if (ret < 0)
    {
      printf("lcdbench: GETPLANEINFO 失败: %d\n", ret);
      close(fd);
      return 1;
    }

  xres = vinfo.xres;
  yres = vinfo.yres;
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

  if (soak > 0)
    {
      run_soak(fd, buf, &area, frame_bytes, soak);
      free(buf);
      close(fd);
      printf("\nlcdbench: done\n");
      return 0;
    }

  printf("  每个图案跑 %d 次，取平均/中位/P95/最小/最大\n\n", rounds);

  fill_color(buf, npix, C_RED);
  run_pattern(fd, "纯红", buf, &area, frame_bytes, rounds);

  fill_color(buf, npix, C_GREEN);
  run_pattern(fd, "纯绿", buf, &area, frame_bytes, rounds);

  fill_color(buf, npix, C_BLUE);
  run_pattern(fd, "纯蓝", buf, &area, frame_bytes, rounds);

  fill_checker(buf, xres, yres, 16);
  run_pattern(fd, "棋盘格", buf, &area, frame_bytes, rounds);

  fill_marker(buf, xres, yres);
  run_pattern(fd, "方向标记", buf, &area, frame_bytes, rounds);

  free(buf);
  close(fd);

  printf("\n判据：\n");
  printf("  1) 纯红/纯绿/纯蓝 三个画面颜色正确，若红蓝互换算通道字节序问题\n");
  printf("  2) 棋盘格 16x16 对齐，无错位、无斜纹\n");
  printf("  3) 方向标记的三角形在左上角、红条在左下角；上下或左右翻转说明行列设置错\n");
  printf("  4) 对比要看 平均 与 P95 两个数：平均值掩盖抖动，P95 反映偶发卡顿\n");
  printf("  5) 压测模式（-s 秒数）单独跑一次，失败次数必须为 0\n");
  printf("\nlcdbench: done\n");
  return 0;
}
