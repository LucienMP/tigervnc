/* xdamagetrigger.c — persistent damage generator for latency tests.
 *
 * Connects to $DISPLAY once, then for every line read on stdin fills a
 * rectangle on the root window with an alternating colour (so pixels
 * really change and the ComparingUpdateTracker cannot filter the
 * update), XSyncs, and acks with a line on stdout. Being persistent,
 * trials pay no process-spawn cost.
 *
 *   xdamagetrigger [x y w h]     (default 300 200 160 120)
 */

#include <stdio.h>
#include <stdlib.h>

#include <X11/Xlib.h>

int main(int argc, char** argv)
{
  int x = 300, y = 200, w = 160, h = 120;
  if (argc > 4) {
    x = atoi(argv[1]);
    y = atoi(argv[2]);
    w = atoi(argv[3]);
    h = atoi(argv[4]);
  }

  Display* d = XOpenDisplay(NULL);
  if (!d)
    return 1;

  Window root = DefaultRootWindow(d);
  GC gc = XCreateGC(d, root, 0, NULL);
  unsigned long cols[2] = { 0xff4000, 0x0040ff };
  int i = 0;
  char line[64];

  setvbuf(stdout, NULL, _IONBF, 0);
  printf("ready\n");

  while (fgets(line, sizeof(line), stdin)) {
    XSetForeground(d, gc, cols[i ^= 1]);
    XFillRectangle(d, root, gc, x, y, w, h);
    XSync(d, False);
    printf("done\n");
  }

  XCloseDisplay(d);
  return 0;
}
