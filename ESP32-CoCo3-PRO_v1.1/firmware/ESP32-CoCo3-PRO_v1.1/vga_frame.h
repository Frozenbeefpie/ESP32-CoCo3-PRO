// (C) 2026 Luc Dion
// ESP32-CoCo3-PRO: what VGA.cpp needs to describe a picture: pins, timings, and the lines read by the DMA.
// No external library.

#ifndef VGA_FRAME_H
#define VGA_FRAME_H

#include <Arduino.h>
#include <esp_heap_caps.h>
#include <hal/dma_types.h>
#include <rom/cache.h>

// GPIO of each color bit, lowest bit first. -1 = not connected.
struct PinConfig
{
  int r[5], g[6], b[5];
  int hSync, vSync;

  PinConfig() : r{-1, -1, -1, -1, -1}, g{-1, -1, -1, -1, -1, -1}, b{-1, -1, -1, -1, -1}, hSync(-1), vSync(-1) {}
  PinConfig(int r0, int r1, int r2, int r3, int r4,
            int g0, int g1, int g2, int g3, int g4, int g5,
            int b0, int b1, int b2, int b3, int b4, int hs, int vs)
    : r{r0, r1, r2, r3, r4}, g{g0, g1, g2, g3, g4, g5}, b{b0, b1, b2, b3, b4}, hSync(hs), vSync(vs) {}
};

// Timings in pixels and lines. Each stored line is shown vClones times. Polarity 0 = active low.
struct Mode
{
  uint32_t hFront = 0, hSync = 0, hBack = 0, hRes = 0, hPol = 1;
  uint32_t vFront = 0, vSync = 0, vBack = 0, vRes = 0, vPol = 1, vClones = 1;
  uint32_t frequency = 0;   // pixel clock, Hz

  Mode() = default;
  Mode(int hf, int hs, int hb, int width, int vf, int vs, int vb, int height, int hz,
       int hpol = 1, int vpol = 1, int clones = 1)
    : hFront(hf), hSync(hs), hBack(hb), hRes(width), hPol(hpol),
      vFront(vf), vSync(vs), vBack(vb), vRes(height), vPol(vpol), vClones(clones), frequency(hz) {}

  int blankHorizontal() const { return hFront + hSync + hBack; }
  int totalHorizontal() const { return blankHorizontal() + hRes; }
  int blankVertical() const   { return vFront + vSync + vBack; }
  int totalVertical() const   { return blankVertical() + vRes * vClones; }
};

// One block of memory per line, and a ring of DMA descriptors that walks through them for ever.
class VgaFrame
{
public:
  VgaFrame(int line_count, int bytes_per_line, int repeat, bool in_psram, int buffer_count)
    : lines_(line_count), bytes_(bytes_per_line), repeat_(repeat), buffers_(buffer_count), psram_(in_psram)
  {
    const size_t links = (size_t)lines_ * repeat_;
    const size_t rows = (size_t)lines_ * buffers_;
    row_ = (uint8_t **)heap_caps_calloc(rows, sizeof(uint8_t *), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    link_ = (dma_descriptor_t *)heap_caps_aligned_calloc(4, links, sizeof(dma_descriptor_t),
                                                         MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    if (!row_ || !link_) return;
    const size_t align = psram_ ? 64 : 4;
    const uint32_t caps = MALLOC_CAP_8BIT | (psram_ ? MALLOC_CAP_SPIRAM : MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
    for (size_t i = 0; i < rows; i++)
      if (!(row_[i] = (uint8_t *)heap_caps_aligned_calloc(align, 1, bytes_, caps))) return;
    for (size_t i = 0; i < links; i++)
    {
      link_[i].dw0.size = bytes_;
      link_[i].dw0.length = bytes_;
      link_[i].dw0.suc_eof = 0;
      link_[i].dw0.owner = DMA_DESCRIPTOR_BUFFER_OWNER_CPU;
      link_[i].next = &link_[(i + 1) % links];
    }
    attachBuffer(0);
    ok_ = true;
  }

  ~VgaFrame()
  {
    if (row_)
      for (int i = 0; i < lines_ * buffers_; i++) heap_caps_free(row_[i]);
    heap_caps_free(row_);
    heap_caps_free(link_);
  }

  VgaFrame(const VgaFrame &) = delete;
  VgaFrame &operator=(const VgaFrame &) = delete;

  bool isValid() const { return ok_; }
  dma_descriptor_t *getDescriptor() const { return link_; }
  uint8_t *getLineAddr8(int y, int b = 0) const { return row_[b * lines_ + y]; }
  uint16_t *getLineAddr16(int y, int b = 0) const { return (uint16_t *)row_[b * lines_ + y]; }

  // Makes the DMA show buffer b.
  void attachBuffer(int b)
  {
    dma_descriptor_t *d = link_;
    for (int y = 0; y < lines_; y++)
      for (int n = 0; n < repeat_; n++) (d++)->buffer = getLineAddr8(y, b);
  }

  // The DMA reads the PSRAM directly: what is still in the cache must be written first.
  void flush(int b)
  {
    if (!psram_) return;
    for (int y = 0; y < lines_; y++) Cache_WriteBack_Addr((uint32_t)getLineAddr8(y, b), bytes_);
  }

private:
  int lines_, bytes_, repeat_, buffers_;
  bool psram_;
  bool ok_ = false;
  uint8_t **row_ = nullptr;
  dma_descriptor_t *link_ = nullptr;
};

#endif
