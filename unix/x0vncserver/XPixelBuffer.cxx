/* Copyright (C) 2007-2008 Constantin Kaplinsky.  All Rights Reserved.
 * Copyright 2014 Pierre Ossman for Cendio AB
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

//
// XPixelBuffer.cxx
//

#ifdef HAVE_CONFIG_H
#include <config.h>
#endif

#include <string.h>
#include <vector>

#include <X11/Xlib.h>

#include <core/Region.h>

#include <x0vncserver/XPixelBuffer.h>

XPixelBuffer::XPixelBuffer(Display *dpy, ImageFactory &factory,
                           const core::Rect& rect)
  : FullFramePixelBuffer(),
    m_poller(nullptr),
    m_dpy(dpy),
    m_image(factory.newImage(dpy, rect.width(), rect.height())),
    m_scratch(nullptr),
    m_offsetLeft(rect.tl.x),
    m_offsetTop(rect.tl.y)
{
  // Fill in the PixelFormat structure of the parent class.
  format = rfb::PixelFormat(m_image->xim->bits_per_pixel,
                            m_image->xim->depth,
                            (m_image->xim->byte_order == MSBFirst),
                            true,
                            m_image->xim->red_mask   >> (ffs(m_image->xim->red_mask) - 1),
                            m_image->xim->green_mask >> (ffs(m_image->xim->green_mask) - 1),
                            m_image->xim->blue_mask  >> (ffs(m_image->xim->blue_mask) - 1),
                            ffs(m_image->xim->red_mask) - 1,
                            ffs(m_image->xim->green_mask) - 1,
                            ffs(m_image->xim->blue_mask) - 1);

  // Set up the remaining data of the parent class.
  setBuffer(rect.width(), rect.height(), (uint8_t *)m_image->xim->data,
            m_image->xim->bytes_per_line * 8 / m_image->xim->bits_per_pixel);

  // Get initial screen image from the X display.
  m_image->get(DefaultRootWindow(m_dpy), m_offsetLeft, m_offsetTop);

  // PollingManager will detect changed pixels.
  m_poller = new PollingManager(dpy, getImage(), factory,
                                m_offsetLeft, m_offsetTop);

  // A second SHM segment lets grabRegion() fetch damage bounding boxes
  // through shared memory; without it, sub-screen grabs fall back to
  // XGetSubImage, which hauls every pixel through the X socket.
  if (dynamic_cast<ShmImage*>(m_image) != nullptr) {
    Image* scratch = factory.newImage(dpy, rect.width(), rect.height());
    m_scratch = dynamic_cast<ShmImage*>(scratch);
    if (m_scratch == nullptr)
      delete scratch;
  }
}

XPixelBuffer::~XPixelBuffer()
{
  delete m_poller;
  delete m_scratch;
  delete m_image;
}

void
XPixelBuffer::grabRegion(const core::Region& region)
{
  core::Rect bb = region.get_bounding_rect().intersect(getRect());

  if (bb.is_empty())
    return;

  // Whole screen: grab straight into the framebuffer segment,
  // zero-copy.
  if (bb == getRect()) {
    m_image->get(DefaultRootWindow(m_dpy), m_offsetLeft, m_offsetTop);
    return;
  }

  // Damage bounding box through the scratch SHM segment: one round
  // trip per update and no pixel data on the X socket, then a straight
  // row copy into the framebuffer. Covers every rect in the region
  // (extra pixels inside the box are fresh screen content; the
  // comparer filters unchanged ones).
  if (m_scratch != nullptr) {
    XImage* tmp = m_scratch->getRectPacked(DefaultRootWindow(m_dpy),
                                           m_offsetLeft + bb.tl.x,
                                           m_offsetTop + bb.tl.y,
                                           bb.width(), bb.height());
    if (tmp != nullptr) {
      int bytesPP = m_image->xim->bits_per_pixel / 8;
      int dstStride = m_image->xim->bytes_per_line;
      uint8_t* dst = (uint8_t*)m_image->xim->data +
                     (size_t)bb.tl.y * dstStride + bb.tl.x * bytesPP;
      const uint8_t* src = (const uint8_t*)tmp->data;
      int rowBytes = bb.width() * bytesPP;

      for (int y = 0; y < bb.height(); y++) {
        memcpy(dst, src, rowBytes);
        dst += dstStride;
        src += tmp->bytes_per_line;
      }

      ShmImage::destroyRectImage(tmp);
      return;
    }
  }

  // Fallback (no SHM): the historical per-rect path.
  std::vector<core::Rect> rects;
  std::vector<core::Rect>::const_iterator i;
  region.get_rects(&rects);
  for (i = rects.begin(); i != rects.end(); i++) {
    grabRect(*i);
  }
}

