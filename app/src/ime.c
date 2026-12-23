#include "ime.h"

#include <psp2/common_dialog.h>
#include <psp2/ime_dialog.h>
#include <vita2d.h>

#include <stdint.h>
#include <string.h>

static void utf8_to_utf16(const char *src, uint16_t *dst, size_t max_units) {
    size_t out = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p && out + 1 < max_units) {
        uint32_t cp = 0;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xE0) == 0xC0 && p[1]) {
            cp = ((*p & 0x1F) << 6) | (p[1] & 0x3F);
            p += 2;
        } else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) {
            cp = ((*p & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            p += 3;
        } else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            cp = ((*p & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F);
            p += 4;
        } else {
            p++;
            continue;
        }
        if (cp <= 0xFFFF) {
            dst[out++] = (uint16_t)cp;
        } else if (out + 2 < max_units) {
            cp -= 0x10000;
            dst[out++] = (uint16_t)(0xD800 | (cp >> 10));
            dst[out++] = (uint16_t)(0xDC00 | (cp & 0x3FF));
        }
    }
    dst[out] = 0;
}

static int utf16_to_utf8(const uint16_t *src, char *dst, size_t max_bytes) {
    size_t out = 0;
    while (*src) {
        uint32_t cp = *src++;
        if (cp >= 0xD800 && cp <= 0xDBFF && *src >= 0xDC00 && *src <= 0xDFFF) {
            cp = 0x10000 + (((cp - 0xD800) << 10) | (*src++ - 0xDC00));
        }
        size_t need=cp<0x80 ? 1 : cp<0x800 ? 2 : cp<0x10000 ? 3 : 4;
        if (out+need>=max_bytes || (cp>=0xD800 && cp<=0xDFFF)) {
            dst[0]=0;
            return 0;
        }
        if (cp < 0x80) {
            dst[out++] = (char)cp;
        } else if (cp < 0x800) {
            dst[out++] = (char)(0xC0 | (cp >> 6));
            dst[out++] = (char)(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            dst[out++] = (char)(0xE0 | (cp >> 12));
            dst[out++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            dst[out++] = (char)(0x80 | (cp & 0x3F));
        } else {
            dst[out++] = (char)(0xF0 | (cp >> 18));
            dst[out++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            dst[out++] = (char)(0x80 | ((cp >> 6) & 0x3F));
            dst[out++] = (char)(0x80 | (cp & 0x3F));
        }
    }
    dst[out] = '\0';
    return 1;
}

int vcs_ime_edit_text(const char *dialog_title_utf8,
                      const char *initial_utf8,
                      char *out_utf8,
                      size_t out_cap,
                      int is_password) {
    static uint16_t title_u16[128];
    static uint16_t initial_u16[256];
    static uint16_t input_u16[256];

    memset(title_u16, 0, sizeof(title_u16));
    memset(initial_u16, 0, sizeof(initial_u16));
    memset(input_u16, 0, sizeof(input_u16));

    utf8_to_utf16(dialog_title_utf8 ? dialog_title_utf8 : "", title_u16, 128);
    utf8_to_utf16(initial_utf8 ? initial_utf8 : "", initial_u16, 256);

    SceImeDialogParam param;
    sceImeDialogParamInit(&param);
    param.supportedLanguages = 0x0001FFFF;
    param.languagesForced = SCE_TRUE;
    param.type = SCE_IME_TYPE_BASIC_LATIN;
    param.option = is_password ? SCE_IME_OPTION_NO_ASSISTANCE : 0;
    param.title = title_u16;
    param.maxTextLength = (out_cap > 255) ? 255 : (SceUInt32)(out_cap - 1);
    param.initialText = initial_u16;
    param.inputTextBuffer = input_u16;

    if (sceImeDialogInit(&param) < 0)
        return 0;

    int confirmed = 0;
    for (;;) {
        vita2d_start_drawing();
        vita2d_clear_screen();
        vita2d_end_drawing();
        vita2d_common_dialog_update();
        vita2d_swap_buffers();

        SceCommonDialogStatus st = sceImeDialogGetStatus();
        if (st == SCE_COMMON_DIALOG_STATUS_FINISHED) {
            SceImeDialogResult res;
            memset(&res, 0, sizeof(res));
            if (sceImeDialogGetResult(&res) >= 0 && res.button == SCE_IME_DIALOG_BUTTON_ENTER) {
                confirmed = utf16_to_utf8(input_u16, out_utf8, out_cap) ? 1 : -1;
            }
        } else if (st == SCE_COMMON_DIALOG_STATUS_RUNNING) {
            continue;
        }
        sceImeDialogTerm();
        vita2d_wait_rendering_done();
        break;
    }
    return confirmed;
}
