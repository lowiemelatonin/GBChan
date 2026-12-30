#include "ppu.h"
#include "display.h"

void ppu_init(PPU *p, uint32_t *fb){
    p->dots = 0;
    p->mode = 0;
    p->frame_ready = 0;
    p->fb = fb;
    p->win_line = 0;
    p->stat_line = 0;
    p->off_dots = 0;
    for(int i = 0; i < 4; i++){
        p->pal.bg[i] = p->pal.obj0[i] = p->pal.obj1[i] = shades[i];
    }
}

static uint32_t cgb_color(const uint8_t *pal, int num, int id){
    int i = num * 8 + id * 2;
    uint16_t c = pal[i] | (pal[i + 1] << 8);

    uint32_t r = c & 31;
    uint32_t g = (c >> 5) & 31;
    uint32_t b = (c >> 10) & 31;

    r = (r << 3) | (r >> 2);
    g = (g << 3) | (g >> 2);
    b = (b << 3) | (b >> 2);

    return 0xFF000000 | (r << 16) | (g << 8) | b;
}

static void render_bg_line(PPU *p, Bus *bus){
    uint8_t ly = bus->io[0x44];
    uint8_t lcdc = bus->io[0x40];
    uint8_t scx = bus->io[0x43];
    uint8_t scy = bus->io[0x42];
    uint8_t bgp = bus->io[0x47];

    if(!bus->cgb && !(lcdc & 0x01)){
        for(int x = 0; x < SCREEN_W; x++){
            p->fb[ly * SCREEN_W + x] = p->pal.bg[bgp & 3];
            p->bg_id[x] = 0;
        }
        return;
    }

    uint16_t map_base = (lcdc & 0x08) ? 0x9C00 : 0x9800;

    for(int x = 0; x < SCREEN_W; x++){
        uint8_t px = x + scx;
        uint8_t py = ly + scy;

        uint16_t off = map_base - 0x8000 + (py / 8) * 32 + (px / 8);
        uint8_t tile = bus->vram[0][off];
        uint8_t attr = bus->cgb ? bus->vram[1][off] : 0;
        uint16_t tile_addr = (lcdc & 0x10) ? tile * 16 : 0x1000 + (int8_t)tile * 16;

        int row = py % 8;
        if(attr & 0x40) row = 7 - row;

        int bank = (attr >> 3) & 1;
        uint8_t lo = bus->vram[bank][tile_addr + row * 2];
        uint8_t hi = bus->vram[bank][tile_addr + row * 2 + 1];

        int bit = 7 - (px % 8);
        if(attr & 0x20) bit = px % 8;

        uint8_t id = (((hi >> bit) & 1) << 1) | ((lo >> bit) & 1);
        p->bg_id[x] = id;
        p->bg_prio[x] = attr >> 7;

        if(bus->cgb){
            p->fb[ly * SCREEN_W + x] = cgb_color(bus->bg_pal, attr & 7, id);
        } else {
            p->fb[ly * SCREEN_W + x] = p->pal.bg[(bgp >> (id * 2)) & 3];
        }
    }
}

static void render_sprites_line(PPU *p, Bus *bus){
    int ly = bus->io[0x44];
    uint8_t lcdc = bus->io[0x40];
    if(!(lcdc & 0x02)) return;

    int height = (lcdc & 0x04) ? 16 : 8;

    int chosen[10];
    int n = 0;
    for(int i = 0; i < 40 && n < 10; i++){
        int y = bus->oam[i * 4] - 16;
        if(ly >= y && ly < y + height) chosen[n++] = i;
    }

    for(int a = 1; a < n && !bus->cgb; a++){
        int cur = chosen[a];
        int cur_x = bus->oam[cur * 4 + 1];
        int b = a - 1;
        while(b >= 0 && bus->oam[chosen[b] * 4 + 1] > cur_x){
            chosen[b + 1] = chosen[b];
            b--;
        }
        chosen[b + 1] = cur;
    }

    for(int x = 0; x < SCREEN_W; x++){
        for(int k = 0; k < n; k++){
            uint8_t *s = &bus->oam[chosen[k] * 4];
            int sx = s[1] - 8;
            if(x < sx || x >= sx + 8) continue;

            uint8_t flags = s[3];

            int row = ly - (s[0] - 16);
            if(flags & 0x40) row = height - 1 - row;

            uint8_t tile = s[2];
            if(height == 16){
                tile = (tile & 0xFE) | (row >= 8 ? 1 : 0);
                row &= 7;
            }

            uint16_t addr = tile * 16 + row * 2;
            int bank = bus->cgb ? (flags >> 3) & 1 : 0;
            uint8_t lo = bus->vram[bank][addr];
            uint8_t hi = bus->vram[bank][addr + 1];

            int col = x - sx;
            int bit = (flags & 0x20) ? col : 7 - col;
            uint8_t id = (((hi >> bit) & 1) << 1) | ((lo >> bit) & 1);

            if(id == 0) continue;
            int behind = flags & 0x80;
            if(bus->cgb) behind = (lcdc & 0x01) && (behind || p->bg_prio[x]);
            if(behind && p->bg_id[x] != 0) break;

            if(bus->cgb){
                p->fb[ly * SCREEN_W + x] = cgb_color(bus->obj_pal, flags & 7, id);
            } else {
                uint8_t pal = bus->io[(flags & 0x10) ? 0x49 : 0x48];
                const uint32_t *colors = (flags & 0x10) ? p->pal.obj1 : p->pal.obj0;
                p->fb[ly * SCREEN_W + x] = colors[(pal >> (id * 2)) & 3];
            }
            break;
        }
    }
}

static void render_window_line(PPU *p, Bus *bus){
    uint8_t ly = bus->io[0x44];
    uint8_t lcdc = bus->io[0x40];
    uint8_t wy = bus->io[0x4A];
    int wx = bus->io[0x4B] - 7;

    if(!(lcdc & 0x20) || (!bus->cgb && !(lcdc & 0x01))) return;
    if(ly < wy || wx >= SCREEN_W) return;

    uint16_t map_base = (lcdc & 0x40) ? 0x9C00 : 0x9800;
    uint8_t bgp = bus->io[0x47];

    for(int x = (wx < 0 ? 0 : wx); x < SCREEN_W; x++){
        int win_x = x - wx;
        int win_y = p->win_line;

        uint16_t off = map_base - 0x8000 + (win_y / 8) * 32 + (win_x / 8);
        uint8_t tile = bus->vram[0][off];
        uint8_t attr = bus->cgb ? bus->vram[1][off] : 0;
        uint16_t tile_addr = (lcdc & 0x10) ? tile * 16 : 0x1000 + (int8_t)tile * 16;

        int row = win_y % 8;
        if(attr & 0x40) row = 7 - row;

        int bank = (attr >> 3) & 1;
        uint8_t lo = bus->vram[bank][tile_addr + row * 2];
        uint8_t hi = bus->vram[bank][tile_addr + row * 2 + 1];

        int bit = 7 - (win_x % 8);
        if(attr & 0x20) bit = win_x % 8;
        uint8_t id = (((hi >> bit) & 1) << 1) | ((lo >> bit) & 1);
        p->bg_id[x] = id;
        p->bg_prio[x] = attr >> 7;

        if(bus->cgb){
            p->fb[ly * SCREEN_W + x] = cgb_color(bus->bg_pal, attr & 7, id);
        } else {
            p->fb[ly * SCREEN_W + x] = p->pal.bg[(bgp >> (id * 2)) & 3];
        }
    }
    p->win_line++;
}

void ppu_step(PPU *p, Bus *bus, uint8_t cycles){
    for(uint8_t i = 0; i < cycles; i++){
        if(!(bus->io[0x40] & 0x80)){
            p->dots = 0;
            p->mode = 0;
            p->win_line = 0;
            p->stat_line = 0;
            bus->io[0x44] = 0;
            bus->io[0x41] &= 0xF8;

            if(++p->off_dots >= 70224){
                p->off_dots = 0;
                for(int k = 0; k < SCREEN_W * SCREEN_H; k++) p->fb[k] = bus->cgb ? 0xFFFFFFFF : p->pal.bg[0];
                p->frame_ready = 1;
            }
            continue;
        }
        p->off_dots = 0;
        p->dots++;

        if(p->dots == 456){
            p->dots = 0;
            bus->io[0x44] = (bus->io[0x44] + 1) % 154;

            if(bus->io[0x44] == 0) p->win_line = 0;
            if(bus->io[0x44] == 144){
                bus->io[0x0F] |= 0x01;
                p->frame_ready = 1;
            }
        }

        uint8_t ly = bus->io[0x44];
        if(p->dots == 252 && ly < 144){
            render_bg_line(p, bus);
            render_window_line(p, bus);
            render_sprites_line(p, bus);
        }

        uint8_t prev_mode = p->mode;

        if(ly >= 144)           p->mode = 1;
        else if(p->dots < 80)   p->mode = 2;
        else if(p->dots < 252)  p->mode = 3;
        else                    p->mode = 0;

        if(p->mode == 0 && prev_mode != 0 && bus->hdma_active && !bus->cpu_halted) hdma_block(bus);

        bus->io[0x41] = (bus->io[0x41] & 0xFC) | p->mode;
        uint8_t stat = bus->io[0x41];

        if(ly == bus->io[0x45]) stat |= 0x04;
        else stat &= ~0x04;

        uint8_t line = 0;
        if((stat & 0x40) && (stat & 0x04)) line = 1;
        if((stat & 0x20) && p->mode == 2)  line = 1;
        if((stat & 0x10) && p->mode == 1)  line = 1;
        if((stat & 0x08) && p->mode == 0)  line = 1;

        if(line && !p->stat_line) bus->io[0x0F] |= 0x02;
        p->stat_line = line;
        bus->io[0x41] = (stat & 0xFC) | p->mode;
    }
}
