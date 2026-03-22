/*
 * splash.c — SinebyCos boot logo
 * 100% frame buffer rendering — no LVGL at all during splash
 * so nothing overwrites our content
 */
#include "splash.h"
#include "display_driver.h"
#include "lvgl.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <math.h>
#include <string.h>
#include <stddef.h>

#define W   480
#define CX  240
#define CY  240

/* RGB565 */
#define RGB565(r,g,b) ((uint16_t)(((r>>3)<<11)|((g>>2)<<5)|(b>>3)))
#define COL_BG  RGB565(  4,  8,  5)
#define COL_EM  RGB565( 46,170,106)
#define COL_SV  RGB565(200,216,240)
#define COL_DIM RGB565( 16, 48, 25)
#define COL_DRK RGB565(  3,  6,  4)

/* ── Pixel font 5×7 ─────────────────────────────────────── */
static const uint8_t s_font5x7[][7] = {
    {0x00,0x00,0x00,0x00,0x00,0x00,0x00}, /* ' ' */
    {0x0E,0x11,0x13,0x15,0x19,0x11,0x0E}, /* '0' */
    {0x04,0x0C,0x04,0x04,0x04,0x04,0x0E}, /* '1' */
    {0x0E,0x11,0x01,0x06,0x08,0x10,0x1F}, /* '2' */
    {0x0E,0x11,0x01,0x06,0x01,0x11,0x0E}, /* '3' */
    {0x02,0x06,0x0A,0x12,0x1F,0x02,0x02}, /* '4' */
    {0x1F,0x10,0x1E,0x01,0x01,0x11,0x0E}, /* '5' */
    {0x0E,0x10,0x10,0x1E,0x11,0x11,0x0E}, /* '6' */
    {0x1F,0x01,0x02,0x04,0x08,0x08,0x08}, /* '7' */
    {0x0E,0x11,0x11,0x0E,0x11,0x11,0x0E}, /* '8' */
    {0x0E,0x11,0x11,0x0F,0x01,0x01,0x0E}, /* '9' */
    {0x0E,0x11,0x11,0x1F,0x11,0x11,0x11}, /* 'A' */
    {0x1E,0x11,0x11,0x1E,0x11,0x11,0x1E}, /* 'B' */
    {0x0E,0x11,0x10,0x10,0x10,0x11,0x0E}, /* 'C' */
    {0x1E,0x11,0x11,0x11,0x11,0x11,0x1E}, /* 'D' */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x1F}, /* 'E' */
    {0x1F,0x10,0x10,0x1E,0x10,0x10,0x10}, /* 'F' */
    {0x0E,0x11,0x10,0x0E,0x01,0x11,0x0E}, /* 'S' */
    {0x00,0x0E,0x01,0x0F,0x11,0x13,0x0D}, /* 'a' */
    {0x00,0x0E,0x11,0x1F,0x10,0x11,0x0E}, /* 'e' */
    {0x04,0x04,0x1F,0x04,0x04,0x04,0x03}, /* 't' */
    {0x04,0x00,0x0C,0x04,0x04,0x04,0x0E}, /* 'i' */
    {0x02,0x00,0x06,0x02,0x02,0x12,0x0C}, /* 'j' */
    {0x00,0x0E,0x11,0x11,0x11,0x11,0x0E}, /* 'o' */
    {0x00,0x1E,0x11,0x11,0x1E,0x10,0x10}, /* 'p' */
    {0x00,0x16,0x19,0x10,0x10,0x10,0x10}, /* 'r' */
    {0x00,0x01,0x01,0x0D,0x13,0x11,0x0F}, /* 'd' */
    {0x10,0x10,0x1E,0x11,0x11,0x11,0x1E}, /* 'b' */
    {0x00,0x11,0x11,0x11,0x0F,0x01,0x0E}, /* 'y' */
    {0x00,0x11,0x11,0x11,0x0A,0x0A,0x04}, /* 'v' */
    {0x00,0x11,0x11,0x15,0x15,0x1B,0x11}, /* 'w' */
    {0x00,0x00,0x00,0x00,0x00,0x04,0x04}, /* '.' */
};
static const char s_font_chars[] = " 0123456789ABCDEFSaetijoprdbyvw.";

static int font_idx(char c)
{
    for (int i = 0; s_font_chars[i]; i++)
        if (s_font_chars[i] == c) return i;
    return 0;
}

/* ── Frame buffer primitives ─────────────────────────────── */
static uint16_t *s_fb = NULL;

static inline void pix(int x, int y, uint16_t c)
{
    if (x>=0&&x<W&&y>=0&&y<W) s_fb[y*W+x]=c;
}

static void fb_fill(uint16_t c)
{
    for (int i=0;i<W*W;i++) s_fb[i]=c;
}

static void fb_ring(int cx,int cy,int r,int w,uint16_t c)
{
    int r1=(r-w)*(r-w), r2=r*r;
    for(int y=-r;y<=r;y++)
        for(int x=-r;x<=r;x++){
            int d=x*x+y*y;
            if(d>=r1&&d<=r2) pix(cx+x,cy+y,c);
        }
}

static void fb_fill_circle(int cx,int cy,int r,uint16_t c)
{
    int r2=r*r;
    for(int y=-r;y<=r;y++)
        for(int x=-r;x<=r;x++)
            if(x*x+y*y<=r2) pix(cx+x,cy+y,c);
}

/* Draw 5×7 glyph rotated at angle_deg, 2×scale */
static void fb_glyph(float cx,float cy,int fi,float angle_deg,uint16_t col)
{
    float rad=angle_deg*3.14159f/180.0f;
    float ca=cosf(rad), sa=sinf(rad);
    const uint8_t *bmp=s_font5x7[fi];
    int S=2; /* scale: each pixel = SxS */
    for(int row=0;row<7;row++){
        for(int col_=0;col_<5;col_++){
            if(!(bmp[row]&(1<<(4-col_)))) continue;
            for(int dy=0;dy<S;dy++) for(int dx=0;dx<S;dx++){
                float ox=(col_*S+dx)-(5*S/2.0f);
                float oy=(row*S+dy)-(7*S/2.0f);
                int px=(int)(cx+ox*ca-oy*sa+0.5f);
                int py=(int)(cy+ox*sa+oy*ca+0.5f);
                pix(px,py,col);
            }
        }
    }
}

/* Draw string horizontally centred at (cx,cy), scale 2 */
static void fb_str(float cx,float cy,const char *s,uint16_t col)
{
    int n=(int)strlen(s);
    float total=n*12.0f; /* 5px + 1 gap * 2scale = 12 */
    float x=cx-total/2.0f+6.0f;
    for(int i=0;s[i];i++){
        fb_glyph(x,cy,font_idx(s[i]),0,col);
        x+=12.0f;
    }
}

/* Draw binary string along arc */
static void fb_arc_binary(const char *text,float start_deg,float end_deg,
                           int radius,uint16_t col)
{
    int n=0;
    for(const char *p=text;*p;p++) if(*p!=' ') n++;
    if(n<2) return;
    float step=(end_deg-start_deg)/(n-1);
    int idx=0;
    for(const char *p=text;*p;p++){
        if(*p==' '){continue;}
        float deg=start_deg+idx*step;
        float rad=deg*3.14159f/180.0f;
        float cx=CX+radius*cosf(rad);
        float cy=CY+radius*sinf(rad);
        fb_glyph(cx,cy,font_idx(*p),deg+90.0f,col);
        idx++;
    }
}

/* Draw horizontal line */
static void fb_hline(int x0,int x1,int y,uint16_t c)
{
    for(int x=x0;x<=x1;x++) pix(x,y,c);
}

void splash_show(lv_obj_t *screen)
{
    (void)screen; /* not used — pure frame buffer */

    s_fb = (uint16_t*)display_get_frame_buffer();
    if (!s_fb) return;

    /* ── Background ─────────────────────────────────── */
    fb_fill(COL_BG);

    /* ── Outer emerald border ring ───────────────────── */
    fb_ring(CX,CY,237,5,COL_EM);
    fb_ring(CX,CY,229,1,RGB565(20,60,30));

    /* ── Inner dark circle + thin ring ──────────────── */
    fb_fill_circle(CX,CY,154,COL_DRK);
    fb_ring(CX,CY,155,2,RGB565(25,90,55));

    /* ── TANVIK binary — top semicircle (198→342°) ───── */
    fb_arc_binary(
        "01010100 01000001 01001110 01010110 01001001 01001011",
        198.0f, 342.0f, 220, COL_EM);

    /* ── SHOURYA binary — bottom semicircle (18→162°) ── */
    fb_arc_binary(
        "01010011 01001000 01001111 01010101 01010010 01011001 01000001",
        18.0f, 162.0f, 220, COL_SV);

    /* ── TANVIK hex — emerald ────────────────────────── */
    fb_str(CX, CY-68, "54  41  4E", COL_EM);
    fb_str(CX, CY-46, "56  49  4B", COL_EM);

    /* ── Divider line ────────────────────────────────── */
    fb_hline(CX-110, CX+110, CY-28, RGB565(30,110,65));

    /* ── SHOURYA hex — silver ────────────────────────── */
    fb_str(CX, CY-10, "53  48  4F",    COL_SV);
    fb_str(CX, CY+12, "55 52 59 41",   COL_SV);

    /* ── "powered by Saiteja" ────────────────────────── */
    fb_str(CX, CY+58, "powered by Saiteja", COL_EM);

    /* ── v1.4.0 ──────────────────────────────────────── */
    fb_str(CX, CY+82, "v1.4.0", COL_DIM);

    /* Hold 5 seconds with WDT feed */
    for (int i=0;i<50;i++) vTaskDelay(pdMS_TO_TICKS(100));
}

bool splash_done(void) { return true; }