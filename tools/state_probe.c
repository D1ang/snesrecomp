/* Does the state writer still lay the bytes down where it did?
 *
 * A state has no table of contents: every part of the machine hands its
 * variables over in order and they land one after another, least
 * significant byte first. Nothing checks that, so a change in the writer
 * that moves a byte would simply make every state ever saved unreadable,
 * and quietly. F5 and F8 keep one on disk, so that matters.
 *
 * This lays every kind of value the writer handles down, prints the bytes,
 * and reads them all back. Build it against both writers and the two files
 * have to be the same:
 *
 *   L=ext/snesrecomp/ext/LakeSnes/snes
 *   cc -O1 -I$L -o /tmp/geleend ext/snesrecomp/tools/state_probe.c $L/statehandler.c
 *   cc -O1 -I$L -o /tmp/onze    ext/snesrecomp/tools/state_probe.c ext/snesrecomp/src/state_native.c
 *   /tmp/geleend > /tmp/a.bin && /tmp/onze > /tmp/b.bin && cmp /tmp/a.bin /tmp/b.bin
 *
 * It exits non-zero if a value does not come back as it went in.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "statehandler.h"

int main(void) {
    bool b1 = true, b2 = false, b3 = true;
    uint8_t u8a = 0x00, u8b = 0x7F, u8c = 0xFF;
    int8_t  s8a = -128, s8b = -1, s8c = 127;
    uint16_t u16a = 0x0000, u16b = 0x1234, u16c = 0xFFFF;
    int16_t  s16a = -32768, s16b = -1, s16c = 32767;
    uint32_t u32a = 0, u32b = 0x89ABCDEF, u32c = 0xFFFFFFFF;
    int32_t  s32a = -2147483647 - 1, s32b = -1, s32c = 2147483647;
    uint64_t u64a = 0, u64b = 0x0123456789ABCDEFull, u64c = ~0ull;
    double   d1 = 0.0, d2 = -1234.5678, d3 = 1e300;
    uint8_t arr[7] = { 1, 2, 3, 250, 251, 252, 253 };
    uint16_t warr[5] = { 0x0001, 0xBEEF, 0x8000, 0x00FF, 0xFF00 };

    StateHandler* sh = sh_init(true, NULL, 0);
    uint32_t id = 0x4653534C, version = 2, length = 0;
    sh_handleInts(sh, &id, &version, &length, NULL);
    sh_handleBools(sh, &b1, &b2, &b3, NULL);
    sh_handleBytes(sh, &u8a, &u8b, &u8c, NULL);
    sh_handleBytesS(sh, &s8a, &s8b, &s8c, NULL);
    sh_handleWords(sh, &u16a, &u16b, &u16c, NULL);
    sh_handleWordsS(sh, &s16a, &s16b, &s16c, NULL);
    sh_handleInts(sh, &u32a, &u32b, &u32c, NULL);
    sh_handleIntsS(sh, &s32a, &s32b, &s32c, NULL);
    sh_handleLongLongs(sh, &u64a, &u64b, &u64c, NULL);
    sh_handleDoubles(sh, &d1, &d2, &d3, NULL);
    sh_handleByteArray(sh, arr, sizeof arr);
    sh_handleWordArray(sh, warr, 5);
    uint32_t marked = (uint32_t)sh->offset;
    sh_placeInt(sh, 8, marked);

    /* a second pass over a bigger array, to walk past the first growth */
    static uint8_t big[300 * 1024];
    for (size_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)(i * 7 + (i >> 9));
    sh_handleByteArray(sh, big, (int)sizeof big);

    int saved = sh->offset;
    fwrite(sh->data, 1, saved, stdout);

    /* and read it all back, to see the same values come out */
    uint8_t* copy = malloc(saved);
    memcpy(copy, sh->data, saved);
    sh_free(sh);
    bool rb1=0,rb2=1,rb3=0; uint8_t ra=1,rb=1,rc=1; int8_t sa=0,sb=0,sc=0;
    uint16_t w1=0,w2=0,w3=0; int16_t sw1=0,sw2=0,sw3=0;
    uint32_t i1=1,i2=1,i3=1; int32_t si1=0,si2=0,si3=0;
    uint64_t l1=1,l2=1,l3=1; double e1=1,e2=1,e3=1;
    uint8_t rarr[7]={0}; uint16_t rwarr[5]={0};
    uint32_t h1=0,h2=0,h3=0;
    sh = sh_init(false, copy, saved);
    sh_handleInts(sh, &h1, &h2, &h3, NULL);
    sh_handleBools(sh, &rb1, &rb2, &rb3, NULL);
    sh_handleBytes(sh, &ra, &rb, &rc, NULL);
    sh_handleBytesS(sh, &sa, &sb, &sc, NULL);
    sh_handleWords(sh, &w1, &w2, &w3, NULL);
    sh_handleWordsS(sh, &sw1, &sw2, &sw3, NULL);
    sh_handleInts(sh, &i1, &i2, &i3, NULL);
    sh_handleIntsS(sh, &si1, &si2, &si3, NULL);
    sh_handleLongLongs(sh, &l1, &l2, &l3, NULL);
    sh_handleDoubles(sh, &e1, &e2, &e3, NULL);
    sh_handleByteArray(sh, rarr, sizeof rarr);
    sh_handleWordArray(sh, rwarr, 5);
    int ok = (rb1==b1)&&(rb2==b2)&&(rb3==b3)&&(ra==u8a)&&(rb==u8b)&&(rc==u8c)
          && (sa==s8a)&&(sb==s8b)&&(sc==s8c)&&(w1==u16a)&&(w2==u16b)&&(w3==u16c)
          && (sw1==s16a)&&(sw2==s16b)&&(sw3==s16c)&&(i1==u32a)&&(i2==u32b)&&(i3==u32c)
          && (si1==s32a)&&(si2==s32b)&&(si3==s32c)&&(l1==u64a)&&(l2==u64b)&&(l3==u64c)
          && (e1==d1)&&(e2==d2)&&(e3==d3)
          && !memcmp(rarr,arr,sizeof arr) && !memcmp(rwarr,warr,sizeof warr)
          && h1==id && h2==version && h3==marked;
    sh_free(sh);
    fprintf(stderr, "%d bytes, terugleggen %s\n", saved, ok ? "klopt" : "KLOPT NIET");
    return ok ? 0 : 1;
}
