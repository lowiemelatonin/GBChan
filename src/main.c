#include "bus.h"
#include "cpu.h"
#include "display.h"
#include "ppu.h"
#include "audio.h"
#include "apu.h"
#include "dmg_palettes.h"
#include <stdio.h>

int main(int argc, char **argv){
    if(argc < 2){
        printf("Correct usage: gbchan <rom.gb|rom.gbc> [t]\n");
        return 1;
    }

    static Bus bus;
    bus_init(&bus);

    if(cart_load(&bus.cart, argv[1])) return 1;
    bus.cgb = (bus.cart.rom[0x143] & 0x80) != 0;
    printf("Mode: %s\n", bus.cgb ? "CGB" : "DMG");

    static uint32_t fb[SCREEN_W * SCREEN_H];

    CPU cpu;
    cpu_init(&cpu, bus.cgb);

    PPU ppu;
    ppu_init(&ppu, fb);

    static APU apu;
    apu_init(&apu);

    int trace = (argc > 2);

    Display d;
    if(display_init(&d, 4)){
        cart_free(&bus.cart);
        return 1;
    }

    Audio au;
    if(audio_init(&au)){
        display_close(&d);
        cart_free(&bus.cart);
        return 1;
    }

    DmgPalette auto_pal = ppu.pal;
    int pal_index = -1;
    if(!bus.cgb){
        uint8_t hash;
        char letter;
        cart_title_id(&bus.cart, &hash, &letter);
        auto_pal = dmg_palette_lookup(hash, letter);
        ppu.pal = auto_pal;
    }

    int running = 1;
    int save_timer = 0;
    while(running){
        uint16_t pc = cpu.pc;
        uint8_t opcode = read_bus(&bus, pc);
        uint8_t cycles;
        if(bus.dma_stall){
            cycles = 4;
            bus.dma_stall -= 4;
        } else {
            cycles = step(&cpu, &bus);
            bus.cpu_halted = cpu.halted;
        }

        if(cycles == 0){
            printf("PC %04X | OP %02X | MissOp!\n", pc, opcode);
            break;
        }
        if(trace) printf("PC %04X | OP %02X\n", pc, opcode);

        if(bus.serial_flag){
            printf("%c", bus.serial_byte);
            fflush(stdout);
            bus.serial_flag = 0;
        }

        timer_tick(&bus, cycles);
        ppu_step(&ppu, &bus, cycles >> bus.double_speed);
        apu_step(&apu, &bus, cycles);

        if(ppu.frame_ready){
            ppu.frame_ready = 0;
            if(bus.cart.dirty && ++save_timer >= 300){
                cart_save(&bus.cart);
                bus.cart.dirty = 0;
                save_timer = 0;
            }
            display_present(&d, fb);
            running = display_poll(&d);

            if(d.palette_next){
                d.palette_next = 0;
                if(!bus.cgb){
                    if(++pal_index >= MANUAL_COUNT) pal_index = -1;
                    ppu.pal = (pal_index < 0) ? auto_pal : manual_palettes[pal_index];
                }
            }
            uint8_t dpad;
            uint8_t buttons;
            display_keys(&dpad, &buttons);
            bus_set_joypad(&bus, dpad, buttons);

            if(apu.n > 0){
                audio_push(&au, apu.buf, apu.n);
                apu.n = 0;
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
    display_close(&d);
    cart_save(&bus.cart);
    cart_free(&bus.cart);
    return 0;
}
