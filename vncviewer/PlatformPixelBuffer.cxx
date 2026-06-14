/* Copyright 2011-2016 Pierre Ossman for Cendio AB
 * 
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * 
 * This software is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 * 
 * You should have received a copy of the GNU General Public License
 * along with this software; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307,
 * USA.
 */

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <assert.h>
#include <stdlib.h>

#if !defined(WIN32) && !defined(__APPLE__)
#include <sys/ipc.h>
#include <sys/shm.h>
#endif

#include <stdexcept>

#include <FL/Fl.H>
#include <FL/x.H>

#include <core/LogWriter.h>

#include "PlatformPixelBuffer.h"

static core::LogWriter vlog("PlatformPixelBuffer");

#if !defined(WIN32) && !defined(__APPLE__)
PlatformPixelBuffer* PlatformPixelBuffer::shmActiveBuffer = nullptr;
bool PlatformPixelBuffer::shmHandlerRegistered = false;
#endif

PlatformPixelBuffer::PlatformPixelBuffer(int width, int height) :
  FullFramePixelBuffer(rfb::PixelFormat(32, 24, false, true,
                                        255, 255, 255, 16, 8, 0),
                       0, 0, nullptr, 0),
  Surface(width, height)
#if !defined(WIN32) && !defined(__APPLE__)
  , shminfo(nullptr), xim(nullptr),
  shmCompletionEventType(0), pendingPuts(0)
#endif
{
#if !defined(WIN32) && !defined(__APPLE__)
  if (!setupShm(width, height)) {
    xim = XCreateImage(fl_display, (Visual*)CopyFromParent, 32,
                       ZPixmap, 0, nullptr, width, height, 32, 0);
    if (!xim)
      throw std::runtime_error("XCreateImage");

    xim->data = (char*)malloc(xim->bytes_per_line * xim->height);
    if (!xim->data)
      throw std::bad_alloc();

    vlog.debug("Using standard XImage");
  }

  setBuffer(width, height, (uint8_t*)xim->data,
            xim->bytes_per_line / (getPF().bpp/8));

  // On X11, the Pixmap backing this Surface is uninitialized.
  clear(0, 0, 0);

  // With MIT-SHM we drive XShmPutImage asynchronously and learn when the
  // server has finished reading our buffer via ShmCompletion events.
  if (shminfo) {
    shmCompletionEventType = XShmGetEventBase(fl_display) + ShmCompletion;
    shmActiveBuffer = this;
    if (!shmHandlerRegistered) {
      Fl::add_system_handler(shmCompletionHandler, nullptr);
      shmHandlerRegistered = true;
    }
  }
#else
  setBuffer(width, height, (uint8_t*)Surface::data, width);
#endif
}

PlatformPixelBuffer::~PlatformPixelBuffer()
{
#if !defined(WIN32) && !defined(__APPLE__)
  if (shminfo) {
    // Stop routing completion events at us. The handler stays registered for
    // the process; it harmlessly ignores events while no buffer is active.
    if (shmActiveBuffer == this)
      shmActiveBuffer = nullptr;
    // Make sure the server is no longer reading our shared memory before we
    // tear it down.
    if (pendingPuts > 0)
      XSync(fl_display, False);

    vlog.debug("Freeing shared memory XImage");
    XShmDetach(fl_display, shminfo);
    shmdt(shminfo->shmaddr);
    shmctl(shminfo->shmid, IPC_RMID, nullptr);
    delete shminfo;
    shminfo = nullptr;
  }

  // XDestroyImage() will free(xim->data) if appropriate
  if (xim)
    XDestroyImage(xim);
  xim = nullptr;
#endif
}

void PlatformPixelBuffer::commitBufferRW(const core::Rect& r)
{
  FullFramePixelBuffer::commitBufferRW(r);
  mutex.lock();
  damage.assign_union(r);
  mutex.unlock();
}

core::Rect PlatformPixelBuffer::getDamage(void)
{
  core::Rect r;

  mutex.lock();
  r = damage.get_bounding_rect();
  damage.clear();
  mutex.unlock();

#if !defined(WIN32) && !defined(__APPLE__)
  if (r.width() == 0 || r.height() == 0)
    return r;

  GC gc;

  gc = XCreateGC(fl_display, pixmap, 0, nullptr);
  if (shminfo) {
    // Issue the put asynchronously (send_event=True) and return without a
    // blocking round-trip. The server posts a ShmCompletion event when it
    // has finished reading the shared memory; waitForUpdate() ensures that
    // has happened before the next frame overwrites the buffer.
    XShmPutImage(fl_display, pixmap, gc, xim,
                 r.tl.x, r.tl.y, r.tl.x, r.tl.y,
                 r.width(), r.height(), True);
    pendingPuts++;
    XFlush(fl_display);
  } else {
    XPutImage(fl_display, pixmap, gc, xim,
              r.tl.x, r.tl.y, r.tl.x, r.tl.y, r.width(), r.height());
  }
  XFreeGC(fl_display, gc);
#endif

  return r;
}

void PlatformPixelBuffer::waitForUpdate(void)
{
#if !defined(WIN32) && !defined(__APPLE__)
  // In the common case the ShmCompletion event for the previous put has
  // already been delivered to shmCompletionHandler during normal FLTK event
  // processing, so pendingPuts is 0 and this costs nothing. Only when frames
  // arrive faster than the server drains our puts do we pay for a sync — and
  // that sync replaces the per-frame one the old code always did.
  if (pendingPuts <= 0)
    return;

  XSync(fl_display, False);
  // XSync has read every completion event generated by our prior puts into
  // the queue. Reap them here rather than resetting the counter, so a stale
  // event can never be mis-attributed to a later put (which would skip a
  // needed sync and tear). Any non-matching events are left for FLTK.
  XEvent ev;
  while (pendingPuts > 0 &&
         XCheckTypedEvent(fl_display, shmCompletionEventType, &ev)) {
    if (((XShmCompletionEvent*)&ev)->drawable == pixmap)
      pendingPuts--;
  }
#endif
}

#if !defined(WIN32) && !defined(__APPLE__)
int PlatformPixelBuffer::shmCompletionHandler(void* event, void* /*data*/)
{
  PlatformPixelBuffer* self = shmActiveBuffer;
  XEvent* xevent = (XEvent*)event;

  if (self == nullptr)
    return 0;

  if (xevent->type == self->shmCompletionEventType &&
      ((XShmCompletionEvent*)xevent)->drawable == self->pixmap) {
    if (self->pendingPuts > 0)
      self->pendingPuts--;
    return 1;   // consumed
  }

  return 0;     // not ours; let other handlers / FLTK process it
}
#endif

#if !defined(WIN32) && !defined(__APPLE__)

static bool caughtError;

static int XShmAttachErrorHandler(Display* /*dpy*/,
                                  XErrorEvent* /*error*/)
{
  caughtError = true;
  return 0;
}

bool PlatformPixelBuffer::setupShm(int width, int height)
{
  int major, minor;
  Bool pixmaps;
  XErrorHandler old_handler;
  const char *display_name = XDisplayName(nullptr);

  /* Don't use MIT-SHM on remote displays */
  if (*display_name && *display_name != ':')
    return false;

  if (!XShmQueryVersion(fl_display, &major, &minor, &pixmaps))
    return false;

  shminfo = new XShmSegmentInfo;

  xim = XShmCreateImage(fl_display, (Visual*)CopyFromParent, 32,
                        ZPixmap, nullptr, shminfo, width, height);
  if (!xim)
    goto free_shminfo;

  shminfo->shmid = shmget(IPC_PRIVATE,
                          xim->bytes_per_line * xim->height,
                          IPC_CREAT|0600);
  if (shminfo->shmid == -1)
    goto free_xim;

  shminfo->shmaddr = xim->data = (char*)shmat(shminfo->shmid, nullptr, 0);
  shmctl(shminfo->shmid, IPC_RMID, nullptr); // to avoid memory leakage
  if (shminfo->shmaddr == (char *)-1)
    goto free_xim;

  shminfo->readOnly = True;

  // This is the only way we can detect that shared memory won't work
  // (e.g. because we're accessing a remote X11 server)
  caughtError = false;
  old_handler = XSetErrorHandler(XShmAttachErrorHandler);

  if (!XShmAttach(fl_display, shminfo)) {
    XSetErrorHandler(old_handler);
    goto free_shmaddr;
  }

  XSync(fl_display, False);

  XSetErrorHandler(old_handler);

  if (caughtError)
    goto free_shmaddr;

  vlog.debug("Using shared memory XImage");

  return true;

free_shmaddr:
  shmdt(shminfo->shmaddr);

free_xim:
  XDestroyImage(xim);
  xim = nullptr;

free_shminfo:
  delete shminfo;
  shminfo = nullptr;

  return 0;
}

#endif
