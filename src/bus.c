#include "bus.h"
#include <string.h>

void bus_init(Bus *bus){
    memset(bus, 0, sizeof(*bus));
    bus->div_counter = 0xABCC;
    bus->io[0x04] = 0xAB;
    bus->io[0x0F] = 0xE1;
    bus->io[0x40] = 0x91;
    bus->io[0x47] = 0xFC;
    bus->io[0x26] = 0xF1;
    bus->io[0x25] = 0xF3;
    bus->io[0x24] = 0x77;

    memset(bus->bg_pal, 0xFF, sizeof(bus->bg_pal));
}

static uint8_t joy_lines(const Bus *bus){
    uint8_t sel = bus->io[0x00] & 0x30;
    uint8_t out = 0x0F;
    if(!(sel & 0x20)) out &= ~bus->joy_buttons;
    if(!(sel & 0x10)) out &= ~bus->joy_dpad;
    return out & 0x0F;
}

void bus_set_joypad(Bus *bus, uint8_t dpad, uint8_t buttons){
    uint8_t before = joy_lines(bus);
    bus->joy_dpad = dpad & 0x0F;
    bus->joy_buttons = buttons & 0x0F;
    uint8_t after = joy_lines(bus);
    if(before & ~after) bus->io[0x0F] |= 0x10;
}

static uint8_t timer_signal(const Bus *bus){
    static const uint8_t bits[4] = {9, 3, 5, 7};
    uint8_t tac = bus->io[0x07];
    if(!(tac & 0x04)) return 0;
    return (bus->div_counter >> bits[tac & 3]) & 1;
}

static void tima_increment(Bus *bus){
    bus->io[0x05]++;
    if(bus->io[0x05] == 0){
        bus->io[0x05] = bus->io[0x06];
        bus->io[0x0F] |= 0x04;
    }
}

void timer_tick(Bus *bus, uint8_t cycles){
    for(uint8_t i = 0; i < cycles; i++){
        uint8_t before = timer_signal(bus);
        bus->div_counter++;
        uint8_t after = timer_signal(bus);
        if(before && !after) tima_increment(bus);
    }
    bus->io[0x04] = bus->div_counter >> 8;

    if(bus->serial_timer){
        if(bus->serial_timer > cycles){
            bus->serial_timer -= cycles;
        } else {
            bus->serial_timer = 0;

            uint8_t in = 0xFF;
            Bus *p = bus->link;
            if(p && (p->io[0x02] & 0x81) == 0x80){
                in = p->io[0x01];
                p->io[0x01] = bus->io[0x01];
                p->io[0x02] &= 0x7F;
                p->io[0x0F] |= 0x08;
            }
            bus->io[0x01] = in;
            bus->io[0x02] &= 0x7F;
            bus->io[0x0F] |= 0x08;
        }
    }
}

static const uint8_t apu_masks[0x20] = {
    0x80,0x3F,0x00,0xFF,0xBF, 0xFF,0x3F,0x00,0xFF,0xBF, 0x7F,0xFF,0x9F,0xFF,0xBF,
    0xFF,0xFF,0x00,0x00,0xBF, 0x00,0x00,0x70, 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF
};

static uint8_t *vram_ptr(Bus *bus, uint16_t addr){
    uint8_t bank = bus->cgb ? (bus->io[0x4F] & 1) : 0;
    return &bus->vram[bank][addr - 0x8000];
}

static uint8_t *wram_ptr(Bus *bus, uint16_t addr){
    if(addr < 0xD000) return &bus->wram[0][addr - 0xC000];
    uint8_t bank = bus->cgb ? (bus->io[0x70] & 7) : 1;
    if(bank == 0) bank = 1;
    return &bus->wram[bank][addr - 0xD000];
}

static void pal_write(Bus *bus, uint8_t *pal, uint8_t idx_reg, uint8_t val){
    uint8_t idx = bus->io[idx_reg];
    pal[idx & 0x3F] = val;
    if(idx & 0x80) bus->io[idx_reg] = 0x80 | ((idx + 1) & 0x3F);
}

void hdma_block(Bus *bus){
    for(int i = 0; i < 16; i++){
        uint8_t v = read_bus(bus, bus->hdma_src++);
        *vram_ptr(bus, 0x8000 | (bus->hdma_dst++ & 0x1FFF)) = v;
    }
    bus->dma_stall += 32 << bus->double_speed;
    if(--bus->hdma_len == 0) bus->hdma_active = 0;
}

uint8_t read_bus(Bus *bus, uint16_t addr){
    if(addr <= 0x7FFF){
        return cart_read_rom(&bus->cart, addr);
    }
    else if(addr >= 0x8000 && addr <= 0x9FFF){
        return *vram_ptr(bus, addr);
    }
    else if(addr >= 0xA000 && addr <= 0xBFFF){
        return cart_read_ram(&bus->cart, addr);
    }
    else if(addr >= 0xC000 && addr <= 0xDFFF){
        return *wram_ptr(bus, addr);
    }
    else if(addr >= 0xFE00 && addr <= 0xFE9F){
        return bus->oam[addr - 0xFE00];
    }
    else if(addr >= 0xFF00 && addr <= 0xFF7F){
        uint8_t v = bus->io[addr - 0xFF00];
        if(addr == 0xFF00) return 0xC0 | (v & 0x30) | joy_lines(bus);
        if(addr == 0xFF0F) return v | 0xE0;
        if(addr == 0xFF07) return v | 0xF8;
        if(addr == 0xFF41) return v | 0x80;
        if(addr >= 0xFF10 && addr <= 0xFF2F) return v | apu_masks[addr - 0xFF10];
        if(addr == 0xFF4F) return bus->cgb ? (0xFE | v) : 0xFF;
        if(addr == 0xFF70) return bus->cgb ? (0xF8 | v) : 0xFF;
        if(addr == 0xFF4D) return bus->cgb ? ((bus->double_speed << 7) | 0x7E | (v & 1)) : 0xFF;
        if(addr == 0xFF55){
            if(!bus->cgb) return 0xFF;
            return (bus->hdma_active ? 0 : 0x80) | ((bus->hdma_len - 1) & 0x7F);
        }
        if(addr >= 0xFF68 && addr <= 0xFF6B){
            if(!bus->cgb) return 0xFF;
            if(addr == 0xFF69) return bus->bg_pal[bus->io[0x68] & 0x3F];
            if(addr == 0xFF6B) return bus->obj_pal[bus->io[0x6A] & 0x3F];
            return v | 0x40;
        }
        return v;
    }
    else if(addr >= 0xFF80 && addr <= 0xFFFE){
        return bus->hram[addr - 0xFF80];
    }
    else if(addr == 0xFFFF) return bus->ie;
    else if(addr >= 0xE000 && addr <= 0xFDFF){
        return read_bus(bus, addr - 0x2000);
    }
    return 0xFF;
}

void write_bus(Bus *bus, uint16_t addr, uint8_t val){
    if(addr <= 0x7FFF){
        cart_write_rom(&bus->cart, addr, val);
        return;
    }
    else if(addr >= 0x8000 && addr <= 0x9FFF){
        *vram_ptr(bus, addr) = val;
    }
    else if(addr >= 0xA000 && addr <= 0xBFFF){
        cart_write_ram(&bus->cart, addr, val);
    }
    else if(addr >= 0xC000 && addr <= 0xDFFF){
        *wram_ptr(bus, addr) = val;
    }
    else if(addr >= 0xFE00 && addr <= 0xFE9F){
        bus->oam[addr - 0xFE00] = val;
    }
    else if(addr >= 0xFF00 && addr <= 0xFF7F){
        if(addr >= 0xFF10 && addr <= 0xFF25 && !(bus->io[0x26] & 0x80)){
            if(addr == 0xFF11 || addr == 0xFF16) val &= 0x3F;
            else if(addr != 0xFF1B && addr != 0xFF20) return;
        }
        switch(addr){
            case 0xFF26:
                if(val & 0x80){
                    bus->io[0x26] |= 0x80;
                } else {
                    memset(&bus->io[0x10], 0, 0x16);
                    bus->io[0x26] = 0;
                }
                break;
            case 0xFF14:
                bus->io[0x14] = val;
                bus->nrx4_written |= 1;
                break;
            case 0xFF19:
                bus->io[0x19] = val;
                bus->nrx4_written |= 2;
                break;
            case 0xFF1E:
                bus->io[0x1E] = val;
                bus->nrx4_written |= 4;
                break;
            case 0xFF23:
                bus->io[0x23] = val;
                bus->nrx4_written |= 8;
                break;
            case 0xFF02:
                bus->io[0x02] = val;
                if((val & 0x81) == 0x81){
                    bus->serial_byte = bus->io[0x01];
                    bus->serial_flag = 1;
                    bus->serial_timer = (bus->cgb && (val & 0x02)) ? 128 : 4096;
                } else {
                    bus->serial_timer = 0;
                }
                break;
            case 0xFF04:
                if(timer_signal(bus)) tima_increment(bus);
                bus->div_counter = 0;
                bus->io[0x04] = 0;
                break;
            case 0xFF07: {
                uint8_t before = timer_signal(bus);
                bus->io[0x07] = val;
                if(before && !timer_signal(bus)) tima_increment(bus);
                break;
            }
            case 0xFF11:
                bus->io[0x11] = val;
                bus->len_written |= 1;
                break;
            case 0xFF16:
                bus->io[0x16] = val;
                bus->len_written |= 2;
                break;
            case 0xFF1B:
                bus->io[0x1B] = val;
                bus->len_written |= 4;
                break;
            case 0xFF20:
                bus->io[0x20] = val;
                bus->len_written |= 8;
                break;
            case 0xFF41:
                bus->io[0x41] = (bus->io[0x41] & 0x07) | (val & 0x78);
                break;
            case 0xFF44:
                break;
            case 0xFF46: {
                bus->io[0x46] = val;
                uint16_t src = (uint16_t)val << 8;
                if(src >= 0xE000) src -= 0x2000;
                for(uint16_t i = 0; i < 0xA0; i++){
                    bus->oam[i] = read_bus(bus, src + i);
                }
                break;
            }
            case 0xFF69:
                if(bus->cgb) pal_write(bus, bus->bg_pal, 0x68, val);
                break;
            case 0xFF6B:
                if(bus->cgb) pal_write(bus, bus->obj_pal, 0x6A, val);
                break;
            case 0xFF51:
                bus->hdma_src = (bus->hdma_src & 0x00FF) | (val << 8);
                break;
            case 0xFF52:
                bus->hdma_src = (bus->hdma_src & 0xFF00) | (val & 0xF0);
                break;
            case 0xFF53:
                bus->hdma_dst = (bus->hdma_dst & 0x00FF) | ((val & 0x1F) << 8);
                break;
            case 0xFF54:
                bus->hdma_dst = (bus->hdma_dst & 0xFF00) | (val & 0xF0);
                break;
            case 0xFF55:
                if(!bus->cgb) break;
                if(bus->hdma_active && !(val & 0x80)){
                    bus->hdma_active = 0;
                    bus->hdma_len = (val & 0x7F) + 1;
                    break;
                }
                bus->hdma_len = (val & 0x7F) + 1;

                if(val & 0x80){
                    bus->hdma_active = 1;
                    if(!(bus->io[0x40] & 0x80) || (bus->io[0x41] & 0x03) == 0) hdma_block(bus);
                } else {
                    while(bus->hdma_len) hdma_block(bus);
                }
                break;
            default:
                bus->io[addr - 0xFF00] = val;
                break;
        }
    }
    else if(addr >= 0xFF80 && addr <= 0xFFFE){
        bus->hram[addr - 0xFF80] = val;
    }
    else if(addr == 0xFFFF) bus->ie = val;
    else if(addr >= 0xE000 && addr <= 0xFDFF){
        write_bus(bus, addr - 0x2000, val);
    }
}
