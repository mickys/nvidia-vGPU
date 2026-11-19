/* Included by the Mesa demos 8.4.0 wglgears qualification patch. */
#include <stdint.h>

enum { SWAPS_PER_SIZE = 4, LEGACY_DEADLINE_MS = 12000, SAMPLE_BUDGET_MS = 3000 };

static ULONGLONG started;
static ULONGLONG loop_started;
static ULONGLONG first_swap_at;
static int legacy_cost;

static void
phase(const char *name, unsigned frame)
{
   ULONGLONG now = GetTickCount64();
   printf("Phase=%s Frame=%u ElapsedMs=%llu LoopMs=%llu LegacyExpired=%d\n",
          name, frame, now - started, loop_started ? now - loop_started : 0,
          first_swap_at && now - first_swap_at >= LEGACY_DEADLINE_MS);
}

static void
pump_messages(void)
{
   MSG msg;
   while (PeekMessage(&msg, NULL, 0, 0, PM_REMOVE)) {
      if (msg.message == WM_QUIT)
         exit(22);
      TranslateMessage(&msg);
      DispatchMessage(&msg);
   }
}

struct sample {
   unsigned owned, red, green, blue;
   uint64_t hash;
};

static void
add_pixel(struct sample *sample, unsigned red, unsigned green, unsigned blue)
{
   sample->red += red > 48 && red > green * 2 && red > blue * 2;
   sample->green += green > 48 && green > red * 2 && green > blue * 2;
   sample->blue += blue > 48 && blue > red * 2 && blue > green * 2;
   sample->hash ^= (red << 16) | (green << 8) | blue;
   sample->hash *= UINT64_C(1099511628211);
}

static int
owned(POINT point)
{
   return WindowFromPoint(point) == hWnd;
}

static struct sample
desktop_sample(int width, int height, int use_getpixel)
{
   struct sample sample = {0, 0, 0, 0, UINT64_C(14695981039346656037)};
   POINT origin = {0, 0};
   HDC screen = GetDC(NULL);
   HDC memory = NULL;
   HBITMAP bitmap = NULL;
   HGDIOBJ previous = NULL;
   unsigned char *pixels = NULL;

   if (!screen || !ClientToScreen(hWnd, &origin))
      goto cleanup;
   if (!use_getpixel) {
      BITMAPINFO info = {0};
      info.bmiHeader.biSize = sizeof(info.bmiHeader);
      info.bmiHeader.biWidth = width;
      info.bmiHeader.biHeight = -height;
      info.bmiHeader.biPlanes = 1;
      info.bmiHeader.biBitCount = 32;
      info.bmiHeader.biCompression = BI_RGB;
      memory = CreateCompatibleDC(screen);
      bitmap = CreateDIBSection(screen, &info, DIB_RGB_COLORS,
                                (void **)&pixels, NULL, 0);
      if (!memory || !bitmap)
         goto cleanup;
      previous = SelectObject(memory, bitmap);
      if (!previous || previous == HGDI_ERROR ||
          !BitBlt(memory, 0, 0, width, height, screen, origin.x, origin.y,
                  SRCCOPY | CAPTUREBLT) || !GdiFlush())
         goto cleanup;
   }

   for (int row = 0; row < 25; ++row) {
      for (int column = 0; column < 25; ++column) {
         int x = (2 * column + 1) * width / 50;
         int y = (2 * row + 1) * height / 50;
         POINT point = {origin.x + x, origin.y + y};
         if (!owned(point))
            continue;
         if (use_getpixel) {
            COLORREF pixel = GetPixel(screen, point.x, point.y);
            if (pixel == CLR_INVALID)
               continue;
            add_pixel(&sample, GetRValue(pixel), GetGValue(pixel), GetBValue(pixel));
         } else {
            const unsigned char *pixel = pixels + 4 * (y * width + x);
            add_pixel(&sample, pixel[2], pixel[1], pixel[0]);
         }
         ++sample.owned;
      }
   }

cleanup:
   if (previous && previous != HGDI_ERROR)
      SelectObject(memory, previous);
   if (bitmap)
      DeleteObject(bitmap);
   if (memory)
      DeleteDC(memory);
   if (screen)
      ReleaseDC(NULL, screen);
   return sample;
}

static void
log_sample(const char *method, unsigned frame, int width, int height,
           struct sample sample)
{
   printf("Sample=%s Frame=%u Client=%dx%d Owned=%u RGB=%u,%u,%u Hash=%016llx\n",
          method, frame, width, height, sample.owned, sample.red, sample.green,
          sample.blue, (unsigned long long)sample.hash);
}

static void
measure_readback(int width, int height)
{
   struct sample sample = {0, 0, 0, 0, UINT64_C(14695981039346656037)};
   size_t count = (size_t)width * height;
   unsigned char *pixels = malloc(4 * count);
   if (!pixels)
      exit(23);
   phase("readback.begin", 1);
   glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
   phase("readback.end", 1);
   check_gl("glReadPixels");
   for (size_t i = 0; i < count; ++i)
      add_pixel(&sample, pixels[4*i], pixels[4*i+1], pixels[4*i+2]);
   free(pixels);
   log_sample("backbuffer", 1, width, height, sample);
   if (!sample.red || !sample.green || !sample.blue)
      exit(23);
}

static void
resize_client(int width, int height, unsigned frame)
{
   RECT outer = {0, 0, width, height};
   if (!AdjustWindowRectEx(&outer, GetWindowLong(hWnd, GWL_STYLE), FALSE,
                           GetWindowLong(hWnd, GWL_EXSTYLE)))
      exit(25);
   phase("SetWindowPos.begin", frame);
   BOOL ok = SetWindowPos(hWnd, NULL, 0, 0, outer.right - outer.left,
                          outer.bottom - outer.top, SWP_NOMOVE | SWP_NOZORDER |
                          SWP_NOACTIVATE);
   DWORD error = ok ? ERROR_SUCCESS : GetLastError();
   phase("SetWindowPos.end", frame);
   printf("SetWindowPos=%d Error=%lu\n", ok, error);
   if (!ok)
      exit(25);
}

static void
event_loop(void)
{
   uint64_t last_visible_hash = 0;
   unsigned before = 0, after = 0;

   unsigned swaps_per_size = legacy_cost ? 1 : SWAPS_PER_SIZE;

   loop_started = GetTickCount64();
   for (unsigned frame = 1; frame <= 2 * swaps_per_size; ++frame) {
      int resized = frame > swaps_per_size;
      int width = resized ? 394 : 300;
      int height = resized ? 311 : 300;
      RECT client;
      if (frame == swaps_per_size + 1) {
         resize_client(width, height, frame);
         if (legacy_cost) {
            ULONGLONG elapsed = GetTickCount64() - first_swap_at;
            printf("LegacyCheckpointMs=%llu LegacyDeadlineWouldExit=%d\n",
                   elapsed, elapsed >= LEGACY_DEADLINE_MS);
         }
      }

      phase("messages.begin", frame);
      pump_messages();
      phase("messages.end", frame);
      if (!GetClientRect(hWnd, &client) ||
          client.right != width || client.bottom != height)
         exit(25);

      angle += 2.0;
      phase("draw.begin", frame);
      draw();
      phase("draw.end", frame);
      check_gl("draw()");
      if (legacy_cost && frame == 1)
         measure_readback(width, height);
      phase("swap.begin", frame);
      BOOL ok = SwapBuffers(hDC);
      DWORD error = ok ? ERROR_SUCCESS : GetLastError();
      phase("swap.end", frame);
      printf("Swap=%d Frame=%u Error=%lu\n", ok, frame, error);
      if (!ok)
         exit(21);

      if (frame == 1)
         first_swap_at = GetTickCount64();

      ULONGLONG deadline = GetTickCount64() + SAMPLE_BUDGET_MS;
      for (;;) {
         Sleep(50);
         phase("BitBlt.begin", frame);
         struct sample sample = desktop_sample(width, height, 0);
         phase("BitBlt.end", frame);
         log_sample("BitBlt", frame, width, height, sample);
         if (sample.owned == 625 && sample.red && sample.green && sample.blue &&
             sample.hash != last_visible_hash) {
            last_visible_hash = sample.hash;
            if (resized)
               ++after;
            else
               ++before;
            printf("Visible Frame=%u Client=%dx%d Hash=%016llx\n",
                   frame, width, height, (unsigned long long)sample.hash);
            break;
         }
         if (GetTickCount64() >= deadline) {
            printf("VisibilityTimeout Frame=%u Before=%u After=%u\n",
                   frame, before, after);
            exit(24);
         }
      }
      if (legacy_cost && resized) {
         phase("GetPixel.begin", frame);
         struct sample sample = desktop_sample(width, height, 1);
         phase("GetPixel.end", frame);
         log_sample("GetPixel", frame, width, height, sample);
      }
   }
   printf("VisibleBefore=%u VisibleAfter=%u\n", before, after);
}
