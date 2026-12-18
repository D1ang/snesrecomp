/* Writing the machine's state out, and reading it back.
 *
 * Every part of the machine hands its own variables to the same few calls,
 * which lay them down one after another, least significant byte first. The
 * order the parts are visited in is the format: there is no table of
 * contents and nothing is named, so a state only means anything to a build
 * that walks the machine in exactly the same order. That is why this file
 * lays the bytes down exactly as the vendored one did -- F5 and F8 write a
 * state to smk_state.sav and read it back, and a state written yesterday
 * has to load today.
 *
 * It is also what the harness that checks a translated routine against the
 * chip leans on: it saves the machine before every routine it tries and
 * puts it back afterwards, so the two run from the same starting point.
 *
 * Three things are different from the vendored version, none of them in
 * the bytes:
 *
 *  - sh_handleFloats is gone. Nothing in this program ever called it, and
 *    it read a float out of a byte array through a cast, which is not
 *    something a compiler has to let you do.
 *  - sh_handleDoubles stays, because the machine keeps its catch-up in one,
 *    but it copies the bytes instead of casting them.
 *  - Reading past the end of a state used to return zeroes with a comment
 *    saying it should never happen. Now it says so. A truncated state that
 *    loads quietly is worse than one that refuses.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdarg.h>

#include "statehandler.h"

/* A state of this machine is a little over 200 KiB -- 128 of work memory,
 * 64 of sound memory, the video memory and the registers -- so it starts
 * there rather than at a kilobyte and doubling eight times. */
#define SH_FIRST_SIZE (256 * 1024)

StateHandler* sh_init(bool saving, const uint8_t* data, int size) {
    StateHandler* sh = calloc(1, sizeof(StateHandler));
    sh->saving = saving;
    sh->offset = 0;
    if (saving) {
        sh->allocSize = SH_FIRST_SIZE;
        sh->data = malloc(sh->allocSize);
    } else {
        sh->allocSize = size;
        sh->data = malloc(size > 0 ? size : 1);
        if (size > 0) memcpy(sh->data, data, size);
    }
    return sh;
}

void sh_free(StateHandler* sh) {
    free(sh->data);
    free(sh);
}

static void sh_writeByte(StateHandler* sh, uint8_t val) {
    if (sh->offset >= sh->allocSize) {
        int bigger = sh->allocSize * 2;
        uint8_t* moved = realloc(sh->data, bigger);
        if (moved == NULL) {
            fprintf(stderr, "state: geen geheugen meer voor een toestand van"
                            " %d bytes\n", bigger);
            abort();
        }
        sh->data = moved;
        sh->allocSize = bigger;
    }
    sh->data[sh->offset++] = val;
}

static uint8_t sh_readByte(StateHandler* sh) {
    if (sh->offset >= sh->allocSize) {
        static bool said;
        if (!said) {
            said = true;
            fprintf(stderr, "state: deze toestand is op na %d bytes, en er wordt"
                            " nog meer uit gelezen -- hij is afgekapt of hoort"
                            " bij een andere build\n", sh->allocSize);
        }
        sh->offset++;
        return 0;
    }
    return sh->data[sh->offset++];
}

/* Every whole number goes down the same way: as many bytes as it is wide,
 * least significant first. The signed calls are the same bytes; only what
 * the caller keeps them in differs. */
static void sh_number(StateHandler* sh, void* at, int width, bool sign) {
    if (sh->saving) {
        uint64_t val = 0;
        switch (width) {
            case 1: val = sign ? (uint64_t)(uint8_t) *(int8_t*)at  : *(uint8_t*)at;  break;
            case 2: val = sign ? (uint64_t)(uint16_t)*(int16_t*)at : *(uint16_t*)at; break;
            case 4: val = sign ? (uint64_t)(uint32_t)*(int32_t*)at : *(uint32_t*)at; break;
            default: memcpy(&val, at, 8); break;
        }
        for (int i = 0; i < width; i++) sh_writeByte(sh, (uint8_t)(val >> (i * 8)));
    } else {
        uint64_t val = 0;
        for (int i = 0; i < width; i++) val |= (uint64_t)sh_readByte(sh) << (i * 8);
        switch (width) {
            case 1: if (sign) *(int8_t*)at  = (int8_t)val;  else *(uint8_t*)at  = (uint8_t)val;  break;
            case 2: if (sign) *(int16_t*)at = (int16_t)val; else *(uint16_t*)at = (uint16_t)val; break;
            case 4: if (sign) *(int32_t*)at = (int32_t)val; else *(uint32_t*)at = (uint32_t)val; break;
            default: memcpy(at, &val, 8); break;
        }
    }
}

#define SH_LIST(type, body)                     \
    va_list args;                               \
    va_start(args, sh);                         \
    for (;;) {                                  \
        type* v = va_arg(args, type*);          \
        if (v == NULL) break;                   \
        body;                                   \
    }                                           \
    va_end(args)

void sh_handleBools(StateHandler* sh, ...) {
    SH_LIST(bool, {
        if (sh->saving) sh_writeByte(sh, *v ? 1 : 0);
        else            *v = sh_readByte(sh) > 0;
    });
}

void sh_handleBytes(StateHandler* sh, ...)     { SH_LIST(uint8_t,  sh_number(sh, v, 1, false)); }
void sh_handleBytesS(StateHandler* sh, ...)    { SH_LIST(int8_t,   sh_number(sh, v, 1, true)); }
void sh_handleWords(StateHandler* sh, ...)     { SH_LIST(uint16_t, sh_number(sh, v, 2, false)); }
void sh_handleWordsS(StateHandler* sh, ...)    { SH_LIST(int16_t,  sh_number(sh, v, 2, true)); }
void sh_handleInts(StateHandler* sh, ...)      { SH_LIST(uint32_t, sh_number(sh, v, 4, false)); }
void sh_handleIntsS(StateHandler* sh, ...)     { SH_LIST(int32_t,  sh_number(sh, v, 4, true)); }
void sh_handleLongLongs(StateHandler* sh, ...) { SH_LIST(uint64_t, sh_number(sh, v, 8, false)); }

/* The machine keeps the time the sound chip still has to make up in a
 * double. Its bytes go down as they lie in memory, which is what the
 * vendored version did too, by casting; this copies them. */
void sh_handleDoubles(StateHandler* sh, ...) {
    SH_LIST(double, {
        uint64_t bits;
        if (sh->saving) {
            memcpy(&bits, v, sizeof bits);
            for (int i = 0; i < 8; i++) sh_writeByte(sh, (uint8_t)(bits >> (i * 8)));
        } else {
            bits = 0;
            for (int i = 0; i < 8; i++) bits |= (uint64_t)sh_readByte(sh) << (i * 8);
            memcpy(v, &bits, sizeof bits);
        }
    });
}

void sh_handleByteArray(StateHandler* sh, uint8_t* data, int size) {
    if (sh->saving) for (int i = 0; i < size; i++) sh_writeByte(sh, data[i]);
    else            for (int i = 0; i < size; i++) data[i] = sh_readByte(sh);
}

void sh_handleWordArray(StateHandler* sh, uint16_t* data, int size) {
    for (int i = 0; i < size; i++) sh_number(sh, &data[i], 2, false);
}

/* Go back and fill in a number that was not known yet when its place was
 * passed -- the length of the state, which is only known once it is whole. */
void sh_placeInt(StateHandler* sh, int location, uint32_t value) {
    while (sh->offset < location + 4) sh_writeByte(sh, 0);
    for (int i = 0; i < 4; i++) sh->data[location + i] = (uint8_t)(value >> (i * 8));
}
