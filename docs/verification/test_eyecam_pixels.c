/* SPDX-License-Identifier: Apache-2.0 */
/* AI-assisted: Host-side ASan/UBSan unit test for eyecam_pixels.h, verified manually. */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "eyecam_pixels.h"

static void test_pixel_swap(void)
{
  assert(camera_pixel(0x1234, false) == 0x1234);
  assert(camera_pixel(0x1234, true) == 0x3412);
  assert(camera_pixel(0x00ff, true) == 0xff00);
  assert(camera_pixel(0xf800, false) == 0xf800);
}

static void test_preview_modes(void)
{
  uint16_t *src = (uint16_t *)malloc(CAM_BYTES);
  uint16_t *dst = (uint16_t *)malloc(LCD_BYTES);
  assert(src != NULL && dst != NULL);

  for (int y = 0; y < CAM_H; y++)
    {
      for (int x = 0; x < CAM_W; x++)
        {
          src[y * CAM_W + x] = (uint16_t)(((y & 0xff) << 8) | (x & 0xff));
        }
    }

  /* 1. Centered crop (fit=false, mirror=false, swap=false) */
  memset(dst, 0xaa, LCD_BYTES);
  camera_preview(dst, src, false, false, false);
  assert(dst[0] == src[40]);
  assert(dst[LCD_W - 1] == src[40 + LCD_W - 1]);
  assert(dst[(LCD_H - 1) * LCD_W + 120] == src[(LCD_H - 1) * CAM_W + 160]);

  /* 2. Centered crop + mirror + byte swap */
  camera_preview(dst, src, false, true, true);
  assert(dst[LCD_W - 1] == camera_pixel(src[40], true));

  /* 3. Fit mode (320x240 -> 240x180 with 30-row top/bottom letterbox) */
  memset(dst, 0x55, LCD_BYTES);
  camera_preview(dst, src, true, false, false);
  for (int i = 0; i < 30 * LCD_W; i++)
    {
      assert(dst[i] == 0);
      assert(dst[(210 * LCD_W) + i] == 0);
    }
  assert(dst[30 * LCD_W + 0] == src[0]);
  assert(dst[(30 + 90) * LCD_W + 150] == src[120 * CAM_W + 200]);

  /* 4. Fit + mirror + swap */
  camera_preview(dst, src, true, true, true);
  assert(dst[30 * LCD_W + (LCD_W - 1)] == camera_pixel(src[0], true));

  free(src);
  free(dst);
}

static void test_bmp_header_and_rows(void)
{
  uint8_t hdr[54];
  bmp_header(hdr);
  assert(hdr[0] == 'B' && hdr[1] == 'M');
  uint32_t file_size = hdr[2] | ((uint32_t)hdr[3] << 8) |
                       ((uint32_t)hdr[4] << 16) | ((uint32_t)hdr[5] << 24);
  uint32_t img_size = hdr[34] | ((uint32_t)hdr[35] << 8) |
                      ((uint32_t)hdr[36] << 16) | ((uint32_t)hdr[37] << 24);
  uint32_t w = hdr[18] | ((uint32_t)hdr[19] << 8);
  uint32_t h = hdr[22] | ((uint32_t)hdr[23] << 8);
  assert(file_size == 230454);
  assert(img_size == 230400);
  assert(w == 320 && h == 240);
  assert(hdr[26] == 1 && hdr[28] == 24);

  uint16_t row[CAM_W];
  uint8_t out[CAM_W * 3];
  memset(row, 0, sizeof(row));
  row[0] = 0xf800; /* Pure Red */
  row[1] = 0x07e0; /* Pure Green */
  row[2] = 0x001f; /* Pure Blue */
  row[3] = 0xffff; /* Pure White */
  row[4] = 0x0000; /* Pure Black */

  bmp_row(out, row, false);
  assert(out[0] == 0 && out[1] == 0 && out[2] == 255);
  assert(out[3] == 0 && out[4] == 255 && out[5] == 0);
  assert(out[6] == 255 && out[7] == 0 && out[8] == 0);
  assert(out[9] == 255 && out[10] == 255 && out[11] == 255);
  assert(out[12] == 0 && out[13] == 0 && out[14] == 0);

  row[0] = 0x00f8;
  bmp_row(out, row, true);
  assert(out[0] == 0 && out[1] == 0 && out[2] == 255);
}

int main(void)
{
  test_pixel_swap();
  test_preview_modes();
  test_bmp_header_and_rows();
  printf("PASS host_verify_eyecam_pixels (pixel swap, crop/fit/mirror preview, 230454B BMP header & RGB565->BGR888)\n");
  return 0;
}
