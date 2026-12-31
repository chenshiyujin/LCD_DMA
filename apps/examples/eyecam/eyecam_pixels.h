/* SPDX-License-Identifier: Apache-2.0 */
/* AI-assisted: OV2640 RGB565 conversion shared by the app and host tests. */
#ifndef EYECAM_PIXELS_H
#define EYECAM_PIXELS_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define CAM_W 320
#define CAM_H 240
#define LCD_W 240
#define LCD_H 240
#define CAM_BYTES (CAM_W * CAM_H * 2)
#define LCD_BYTES (LCD_W * LCD_H * 2)
#define BMP_BYTES (54 + CAM_W * CAM_H * 3)

static inline uint16_t camera_pixel(uint16_t p, bool swap)
{
  return swap ? (uint16_t)((p << 8) | (p >> 8)) : p;
}

/* Preserve aspect ratio. Keep the common centered crop a row memcpy. */

static void camera_preview(uint16_t *dst, const uint16_t *src,
                           bool fit, bool mirror, bool swap)
{
  int rows = fit ? 180 : LCD_H;
  int y;

  if (fit)
    {
      memset(dst, 0, 30 * LCD_W * 2);
      memset(dst + 210 * LCD_W, 0, 30 * LCD_W * 2);
      dst += 30 * LCD_W;
    }

  for (y = 0; y < rows; y++, dst += LCD_W)
    {
      const uint16_t *row = src + (fit ? y * 4 / 3 : y) * CAM_W;
      int x;

      if (!fit && !mirror && !swap)
        {
          memcpy(dst, row + 40, LCD_W * 2);
          continue;
        }

      for (x = 0; x < LCD_W; x++)
        {
          int sx = fit ? x * 4 / 3 : x + 40;
          dst[mirror ? LCD_W - 1 - x : x] = camera_pixel(row[sx], swap);
        }
    }
}

static void bmp_u32(uint8_t *p, uint32_t v)
{
  p[0] = v;
  p[1] = v >> 8;
  p[2] = v >> 16;
  p[3] = v >> 24;
}

static void bmp_header(uint8_t *header)
{
  memset(header, 0, 54);
  header[0] = 'B';
  header[1] = 'M';
  bmp_u32(header + 2, BMP_BYTES);
  bmp_u32(header + 10, 54);
  bmp_u32(header + 14, 40);
  bmp_u32(header + 18, CAM_W);
  bmp_u32(header + 22, CAM_H);
  header[26] = 1;
  header[28] = 24;
  bmp_u32(header + 34, BMP_BYTES - 54);
}

/* Output 24-bit BGR. 320 pixels already satisfy BMP row alignment. */

static void bmp_row(uint8_t *out, const uint16_t *row, bool swap)
{
  int x;
  for (x = 0; x < CAM_W; x++)
    {
      uint16_t p = camera_pixel(row[x], swap);
      unsigned int r = p >> 11;
      unsigned int g = (p >> 5) & 63;
      unsigned int b = p & 31;
      *out++ = (b << 3) | (b >> 2);
      *out++ = (g << 2) | (g >> 4);
      *out++ = (r << 3) | (r >> 2);
    }
}
#endif
