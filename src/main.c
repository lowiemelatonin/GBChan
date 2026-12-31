#include "bus.h"
#include "cpu.h"
#include "display.h"
#include "ppu.h"
#include "audio.h"
#include "apu.h"
#include "dmg_palettes.h"
#include <stdio.h>
#include <string.h>

typedef struct {
    Bus bus;
    CPU cpu;
    PPU ppu;
    APU apu;
    uint32_t fb[SCREEN_W * SCREEN_H];
    DmgPalette auto_pal;
} Console;

static int console_load(Console *c, const char *path){
    bus_init(&c->bus);
    if(cart_load(&c->bus.cart, path)) return 1;
    c->bus.cgb = (c->bus.cart.rom[0x143] & 0x80) != 0;
    printf("Mode: %s\n", c->bus.cgb ? "CGB" : "DMG");

    cpu_init(&c->cpu, c->bus.cgb);
    ppu_init(&c->ppu, c->fb);
    apu_init(&c->apu);

    c->auto_pal = c->ppu.pal;
    if(!c->bus.cgb){
        uint8_t hash;
        char letter;
        cart_title_id(&c->bus.cart, &hash, &letter);
        c->auto_pal = dmg_palette_lookup(hash, letter);
        c->ppu.pal = c->auto_pal;
    }
    return 0;
}

static uint8_t console_step(Console *c){
    uint8_t cycles;
    if(c->bus.dma_stall){
        cycles = 4;
        c->bus.dma_stall -= 4;
    } else {
        cycles = step(&c->cpu, &c->bus);
        c->bus.cpu_halted = c->cpu.halted;
    }
    if(cycles == 0) return 0;

    if(c->bus.serial_flag){
        if(!c->bus.link){
            printf("%c", c->bus.serial_byte);
            fflush(stdout);
        }
        c->bus.serial_flag = 0;
    }

    timer_tick(&c->bus, cycles);
    ppu_step(&c->ppu, &c->bus, cycles >> c->bus.double_speed);
    apu_step(&c->apu, &c->bus, cycles);
    return cycles;
}

int main(int argc, char **argv){
    if(argc < 2){
        printf("Correct usage: gbchan <rom.gb|rom.gbc> [t]\n");
        return 1;
    }

    static Console con, con2;
    if(console_load(&con, argv[1])) return 1;

    int trace = (argc > 2 && strcmp(argv[2], "t") == 0);
    int two = (argc > 2 && !trace);
    if(two){
        if(console_load(&con2, argv[2])) return 1;
        if(con.bus.cart.has_battery && strcmp(con.bus.cart.save_path, con2.bus.cart.save_path) == 0){
            fprintf(stderr, "Both consoles would use the same save. Use a copy of the ROM!\n");
            return 1;
        }
        con.bus.link = &con2.bus;
        con2.bus.link = &con.bus;
    }

    Display d;
    if(display_init(&d, 4)){
        cart_free(&con.bus.cart);
        return 1;
    }

    Display d2;
    if(two && display_init(&d2, 4)){
        display_close(&d);
        return 1;
    }

    Audio au;
    if(audio_init(&au)){
        display_close(&d);
        cart_free(&con.bus.cart);
        return 1;
    }

    int pal_index = -1;
    int running = 1;
    int save_timer = 0;
    
    int pal_index2 = -1;
    int save_timer2 = 0;
    uint64_t time1 = 0, time2 = 0;

    while(running){
        uint16_t pc = con.cpu.pc;
        uint8_t opcode = read_bus(&con.bus, pc);
        uint8_t ran = console_step(&con);
        if(!ran){
            printf("PC %04X | OP %02X | MissOp!\n", pc, opcode);
            break;
        }
        time1 += ran >> con.bus.double_speed;
        if(trace) printf("PC %04X | OP %02X\n", pc, opcode);

        while(two && time2 < time1){
            uint8_t ran2 = console_step(&con2);
            if(!ran2){
                printf("Console 2: MissOp!\n");
                running = 0;
                break;
            }
            time2 += ran2 >> con2.bus.double_speed;
        }

        if(two && con2.ppu.frame_ready){
            con2.ppu.frame_ready = 0;
            if(con2.bus.cart.dirty && ++save_timer2 >= 300){
                cart_save(&con2.bus.cart);
                con2.bus.cart.dirty = 0;
                save_timer2 = 0;
            }
            display_present(&d2, con2.fb);
            con2.apu.n = 0;
        }

        if(con.ppu.frame_ready){
            con.ppu.frame_ready = 0;
            if(con.bus.cart.dirty && ++save_timer >= 300){
                cart_save(&con.bus.cart);
                con.bus.cart.dirty = 0;
                save_timer = 0;
            }
            display_present(&d, con.fb);
            running = display_poll(&d, two ? &d2 : NULL);
            if(two && d2.palette_next){
                d2.palette_next = 0;
                if(!con2.bus.cgb){
                    if(++pal_index2 >= MANUAL_COUNT) pal_index2 = -1;
                    con2.ppu.pal = (pal_index2 < 0) ? con2.auto_pal : manual_palettes[pal_index2];
                }
            }

            if(d.palette_next){
                d.palette_next = 0;
                if(!con.bus.cgb){
                    if(++pal_index >= MANUAL_COUNT) pal_index = -1;
                    con.ppu.pal = (pal_index < 0) ? con.auto_pal : manual_palettes[pal_index];
                }
            }
            uint8_t dpad;
            uint8_t buttons;
            display_keys(&dpad, &buttons);

            SDL_Window *focus = SDL_GetKeyboardFocus();
            int on1 = focus == d.window;
            bus_set_joypad(&con.bus, on1 ? dpad : 0, on1 ? buttons : 0);
            if(two){
                int on2 = focus == d2.window;
                bus_set_joypad(&con2.bus, on2 ? dpad : 0, on2 ? buttons : 0);
            }

            if(con.apu.n > 0){
                audio_push(&au, con.apu.buf, con.apu.n);
                con.apu.n = 0;
            }

            uint32_t wait_start = SDL_GetTicks();
            while(audio_queued(&au) > 11760){
                if(SDL_GetTicks() - wait_start > 100){
                    SDL_ClearQueuedAudio(au.dev);
                    break;
                }
                SDL_Delay(1);
            }
        }
    }

    audio_close(&au);
    if(two){
        display_close(&d2);
        cart_save(&con2.bus.cart);
        cart_free(&con2.bus.cart);
    }
    display_close(&d);
    cart_save(&con.bus.cart);
    cart_free(&con.bus.cart);
    return 0;
}