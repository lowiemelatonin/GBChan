#ifndef PPU_H
#define PPU_H
#include <stdint.h>
#include "bus.h"
#include "display.h"

static const uint32_t shades[4] = {
    0xFFE0F8D0,
    0xFF88C070,
    0xFF346856,
    0xFF081820
};

typedef struct {
    uint32_t bg[4];
    uint32_t obj0[4];
    uint32_t obj1[4];
} DmgPalette;

typedef struct {
    uint16_t dots;
    uint8_t mode;
    uint8_t frame_ready;
    uint32_t *fb;
    uint8_t bg_id[SCREEN_W];
    uint8_t bg_prio[SCREEN_W];
    uint8_t win_line;
    uint8_t stat_line;
    uint32_t off_dots;
    DmgPalette pal;
} PPU;

void ppu_init(PPU *p, uint32_t *fb);
void ppu_step(PPU *p, Bus *bus, uint8_t cycles);
#endif
