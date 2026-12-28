// Compare the real firmware's LCD writes and queued MIDI output on the host.
#include <stdio.h>
#include "gfx.h"
#include "ILI948x_drv.h"

static uint16_t screen[LCD_W * LCD_H];
static int cursor;
void ILI948x_drv_init(void) {}
void ILI948x_drv_init_LCD(void) {}
void ILI948x_drv_deinit_LCD(void) {}
void ILI948x_drv_clear(uint16_t color) {
    for(int i = 0; i < LCD_W * LCD_H; i++) screen[i] = color;
}
void ILI948x_drv_set_xy(int x, int y, int w, int h) {
    cursor = y * LCD_W + x;
}
void ILI948x_drv_send_pixels(uint16_t *pixels, int len) {
    for(int i = 0; i < len; i++) screen[cursor+i] = pixels[i];
    cursor += LCD_W;
}

int main(void) {
    gfx_init();
    gfx_remlcd_set_enabled(1);
    gfx_clear_screen(0); gfx_clear_screen(0);
    if(gfx_remlcd_get_byte()!=0xf0) return 10;
    gfx_remlcd_set_enabled(0);
    for(int i=0;i<8;i++) if(gfx_remlcd_get_byte()<0) return 11;
    if(gfx_remlcd_get_byte()!=0xf7 || gfx_remlcd_get_byte()!=-1) return 12;
    gfx_clear_screen(0);
    if(gfx_remlcd_get_byte()!=-1) return 13;
    gfx_remlcd_set_enabled(1);
    // Saturate the queue, drain it, then exercise wraparound below.
    for(int i=0; i<1000; i++) gfx_fill_rect(0, 0, 1, 1, 0);
    for(int i=0; i<(GFX_REMLCD_CMD_BUFLEN-1)/18; i++) {
        for(int j=0; j<18; j++) {
            int b = gfx_remlcd_get_byte();
            if(j == 0 ? b != 0xf0 : j == 17 ? b != 0xf7 : b < 0 || b > 127) return 1;
        }
    }
    if(gfx_remlcd_get_byte() != -1) return 2;
    gfx_clear_screen(0x123456);
    gfx_fill_rect(145, 260, 160, 137, 0xa3b4c5);
    struct gfx_label label = {.x=7, .y=220, .fg_color=0xf13c20, .bg_color=0x00ddff};
    for(int font=0; font<3; font++) {
        label.font = font;
        for(int base=1; base<127; base+=32) {
            for(int i=0; i<32; i++) {
                label.text[i] = base+i <= 126 ? base+i : ' ';
                label.highlight[i] = i%2;
            }
            gfx_draw_string(&label);
            label.y += 14;
        }
    }
    fwrite(screen, sizeof(screen), 1, stdout);
    int byte;
    while((byte = gfx_remlcd_get_byte()) >= 0) putchar(byte);
}
