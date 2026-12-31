/* SPDX-License-Identifier: Apache-2.0 */
/* AI-assisted: bounded V4L2 preview and full-resolution BMP snapshot. */

#include <nuttx/config.h>
#include <sys/ioctl.h>
#include <sys/videoio.h>
#include <nuttx/lcd/st7789_async.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include "eyecam_pixels.h"

#define NBUF 3
#define WARMUP 2
#define TIMEOUT_MS 2500
#define CAPTURE V4L2_BUF_TYPE_VIDEO_CAPTURE

static int64_t now_us(void)
{
#if defined(CONFIG_ESP32S3_RT_TIMER) && defined(CONFIG_BUILD_FLAT)
  /* The EYE defconfig uses a 10 ms system tick. Use its hardware timer. */
  extern uint64_t esp32s3_rt_timer_time_us(void);
  return esp32s3_rt_timer_time_us();
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
#endif
}

static int write_all(int fd, const uint8_t *p, size_t len)
{
  while (len)
    {
      ssize_t n = write(fd, p, len);
      if (n < 0 && errno == EINTR)
        {
          continue;
        }

      if (n <= 0)
        {
          return n ? -errno : -EIO;
        }

      p += n;
      len -= n;
    }

  return 0;
}

static int snapshot(const char *path, const uint16_t *src, bool swap)
{
  uint8_t row[CAM_W * 3];
  int y;
  int ret;
  int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
  if (fd < 0)
    {
      return -errno;
    }

  bmp_header(row);
  ret = write_all(fd, row, 54);
  for (y = CAM_H - 1; y >= 0 && !ret; y--)
    {
      bmp_row(row, src + y * CAM_W, swap);
      ret = write_all(fd, row, sizeof(row));
    }

  if (close(fd) < 0 && !ret)
    {
      ret = -errno;
    }

  if (ret)
    {
      unlink(path);
    }

  return ret;
}

static int queue_frame(int fd, unsigned int index, uint16_t *ptr)
{
  struct v4l2_buffer b = {0};
  b.type = CAPTURE;
  b.memory = V4L2_MEMORY_USERPTR;
  b.index = index;
  b.m.userptr = (uintptr_t)ptr;
  b.length = CAM_BYTES;
  return ioctl(fd, VIDIOC_QBUF, (uintptr_t)&b);
}

static int dequeue_frame(int fd, struct v4l2_buffer *b)
{
  struct pollfd p = {.fd = fd, .events = POLLIN};
  int64_t end = now_us() + TIMEOUT_MS * 1000;
  for (;;)
    {
      int ms = (int)((end - now_us() + 999) / 1000);
      int ret = ms > 0 ? poll(&p, 1, ms) : 0;
      if (!ret)
        {
          return -ETIMEDOUT;
        }

      if (ret < 0)
        {
          return -errno;
        }

      if (!(p.revents & POLLIN) || (p.revents & (POLLERR | POLLHUP)))
        {
          return -EIO;
        }

      memset(b, 0, sizeof(*b));
      b->type = CAPTURE;
      b->memory = V4L2_MEMORY_USERPTR;
      if (ioctl(fd, VIDIOC_DQBUF, (uintptr_t)b) == 0)
        {
          return 0;
        }

      if (errno != EAGAIN)
        {
          return -errno;
        }
    }
}

int main(int argc, char **argv)
{
  struct v4l2_format fmt = {0};
  struct v4l2_requestbuffers req = {0};
  enum v4l2_buf_type type = CAPTURE;
  struct lcddev_area_s area = {0};
  uint16_t *buffers[NBUF] = {0};
  uint16_t *screen = NULL;
  const uint16_t *frame = NULL;
  const char *path = NULL;
  const char *step = "open /dev/video0";
  bool mirror = false;
  bool swap = false;
  bool fit = false;
  bool display = true;
  bool streaming = false;
  int frames = 0;
  int warmup = WARMUP;
  int bad = 0;
  uint32_t skipped = 0;
  uint32_t previous = 0;
  bool seen = false;
  int consecutive = 0;
  int wanted = 0;
  int lcd = -1;
  int video = -1;
  int64_t start = 0;
  int64_t elapsed;
  int rc = 0;
  int i;

  for (i = 1; i < argc; i++)
    {
      if (!strcmp(argv[i], "-m"))
        mirror = true;
      else if (!strcmp(argv[i], "-b"))
        swap = true;
      else if (!strcmp(argv[i], "-f"))
        fit = true;
      else if (!strcmp(argv[i], "-q"))
        display = false;
      else if (!strcmp(argv[i], "-o") && i + 1 < argc && !path)
        path = argv[++i];
      else if (argv[i][0] >= '0' && argv[i][0] <= '9' && !wanted)
        {
          char *end;
          long n = strtol(argv[i], &end, 10);
          if (*end || n < 1 || n > 100000)
            goto usage;
          wanted = n;
        }
      else
        {
usage:
          puts("camera [1..100000] [-f] [-m] [-b] [-q] [-o /tmp/pic.bmp]");
          puts("-f fit  -m mirror preview  -b swap bytes  -q no LCD");
          return !strcmp(argv[i], "-h") ? 0 : 2;
        }
    }

  if (!wanted)
    wanted = path ? 1 : 120;

  video = open("/dev/video0", O_RDWR | O_NONBLOCK);
  if (video < 0)
    goto ioerror;

  if (display)
    {
      struct fb_videoinfo_s vi;
      struct lcd_planeinfo_s pi;
      step = "open /dev/lcd0";
      lcd = open("/dev/lcd0", O_RDWR);
      if (lcd < 0)
        goto ioerror;
      step = "LCD geometry";
      if (ioctl(lcd, LCDDEVIO_GETVIDEOINFO, (uintptr_t)&vi) < 0 ||
          ioctl(lcd, LCDDEVIO_GETPLANEINFO, (uintptr_t)&pi) < 0)
        goto ioerror;
      if (vi.xres != LCD_W || vi.yres != LCD_H || pi.bpp != 16 ||
          vi.fmt != FB_FMT_RGB16_565)
        {
          rc = -ENOTSUP;
          goto cleanup;
        }

      step = "LCD buffer";
      screen = memalign(64, LCD_BYTES);
      if (!screen)
        {
          rc = -ENOMEM;
          goto cleanup;
        }

      area.col_end = LCD_W - 1;
      area.row_end = LCD_H - 1;
      area.stride = LCD_W * 2;
      area.data = (uint8_t *)screen;
    }

  fmt.type = CAPTURE;
  fmt.fmt.pix.width = CAM_W;
  fmt.fmt.pix.height = CAM_H;
  fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_RGB565;
  fmt.fmt.pix.field = V4L2_FIELD_ANY;
  fmt.fmt.pix.sizeimage = CAM_BYTES;
  step = "S_FMT/G_FMT";
  if (ioctl(video, VIDIOC_S_FMT, (uintptr_t)&fmt) < 0 ||
      ioctl(video, VIDIOC_G_FMT, (uintptr_t)&fmt) < 0)
    goto ioerror;
  if (fmt.fmt.pix.width != CAM_W || fmt.fmt.pix.height != CAM_H ||
      fmt.fmt.pix.pixelformat != V4L2_PIX_FMT_RGB565 ||
      (fmt.fmt.pix.bytesperline && fmt.fmt.pix.bytesperline != CAM_W * 2))
    {
      rc = -ENOTSUP;
      goto cleanup;
    }

  req.type = CAPTURE;
  req.memory = V4L2_MEMORY_USERPTR;
  /* Keep the sensor running when the LCD falls behind. A dequeued
   * frame stays outside the ring until queue_frame() returns it.
   */
  req.mode = V4L2_BUF_MODE_RING;
  req.count = NBUF;
  step = "REQBUFS";
  if (ioctl(video, VIDIOC_REQBUFS, (uintptr_t)&req) < 0)
    goto ioerror;
  if (req.count != NBUF)
    {
      rc = -ENOBUFS;
      goto cleanup;
    }

  for (i = 0; i < NBUF; i++)
    {
      step = "USERPTR buffer";
      buffers[i] = memalign(64, CAM_BYTES);
      if (!buffers[i])
        {
          rc = -ENOMEM;
          goto cleanup;
        }

      step = "QBUF";
      if (queue_frame(video, i, buffers[i]) < 0)
        goto ioerror;
    }

  step = "STREAMON";
  if (ioctl(video, VIDIOC_STREAMON, (uintptr_t)&type) < 0)
    goto ioerror;
  streaming = true;
  while (frames < wanted)
    {
      struct v4l2_buffer b;
      step = "wait/DQBUF";
      rc = dequeue_frame(video, &b);
      if (rc < 0)
        goto cleanup;
      if (b.index >= NBUF || b.m.userptr != (uintptr_t)buffers[b.index] ||
          b.length < CAM_BYTES)
        {
          rc = -EPROTO;
          goto cleanup;
        }

      if (seen)
        skipped += b.sequence - previous - 1;
      previous = b.sequence;
      seen = true;

      if ((b.flags & V4L2_BUF_FLAG_ERROR) || b.bytesused != CAM_BYTES)
        {
          bad++;
          if (++consecutive >= 5)
            {
              step = "five invalid frames (check VSYNC/PCLK/DMA)";
              rc = -EIO;
              goto cleanup;
            }
        }
      else
        {
          consecutive = 0;
          if (warmup)
            {
              if (!--warmup)
                start = now_us();
            }
          else
            {
              frame = buffers[b.index];
              if (display)
                {
                  camera_preview(screen, frame, fit, mirror, swap);
                  step = "LCD write";
#ifdef CONFIG_LCD_ST7789_ASYNC
                  if (ioctl(lcd, ST7789IOC_SUBMIT, (uintptr_t)&area) < 0)
#else
                  if (ioctl(lcd, LCDDEVIO_PUTAREA, (uintptr_t)&area) < 0)
#endif
                    goto ioerror;
                }

              if (++frames == wanted)
                break; /* Keep this USERPTR until after the optional save. */
            }
        }

      step = "requeue";
      if (queue_frame(video, b.index, buffers[b.index]) < 0)
        goto ioerror;
    }

  goto cleanup;

ioerror:
  rc = -errno;
cleanup:
  if (streaming && ioctl(video, VIDIOC_STREAMOFF, (uintptr_t)&type) < 0 && !rc)
    {
      rc = -errno;
      step = "STREAMOFF";
    }

#ifdef CONFIG_LCD_ST7789_ASYNC
  if (lcd >= 0 && ioctl(lcd, ST7789IOC_DRAIN, 0UL) < 0 && !rc)
    {
      rc = -errno;
      step = "LCD drain";
    }
#endif

  elapsed = now_us() - start;
  if (video >= 0)
    close(video);
  if (lcd >= 0)
    close(lcd);
  if (!rc && path)
    {
      step = "save BMP";
      rc = snapshot(path, frame, swap);
      if (!rc)
        printf("saved %s (%d bytes)\n", path, BMP_BYTES);
    }

  if (rc < 0)
    printf("camera: %s failed (%d)\n", step, -rc);
  printf("camera: frames=%d invalid=%d skipped=%lu lcd=%d fps=%.2f\n",
         frames, bad, (unsigned long)skipped,
         display, !rc && start && elapsed > 0 ? frames * 1e6 / elapsed : 0.);
  for (i = 0; i < NBUF; i++)
    free(buffers[i]);
  free(screen);
  return rc < 0 ? 1 : 0;
}
