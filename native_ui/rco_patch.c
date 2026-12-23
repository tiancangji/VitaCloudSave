#include "rco_patch.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/clib.h>
#include <zlib.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define SRC_RCO_PATH       "vs0:vsh/online_storage/online_storage_plugin.rco"
#define PATCHED_RCO_PATH   "ux0:data/VitaCloudSave/online_storage_patched.rco"
#define PATCHED_VER_PATH   "ux0:data/VitaCloudSave/online_storage_patched.rco.ver"
#define RCO_PATCH_VER      "v2"

#define IDH_STYLE_BTN      0x4F0120ACU
#define IDH_TEX_ARROW      0xF9CE559EU
#define HASH_BTN_DOWNLOAD  0x48C25C7CU

#define NEW_IDH_TEX_DOWN   0x56435301U
#define NEW_IDH_STYLE_DOWN 0x56435302U

typedef struct __attribute__((packed)) {
    char     magic[4];
    uint32_t version;
    uint32_t tree_off;
    uint32_t tree_sz;
    uint32_t id_off;
    uint32_t id_sz;
    uint32_t idh_off;
    uint32_t idh_sz;
    uint32_t str_off;
    uint32_t str_sz;
    uint32_t wstr_off;
    uint32_t wstr_sz;
    uint32_t hash_off;
    uint32_t hash_sz;
    uint32_t int_off;
    uint32_t int_sz;
    uint32_t flt_off;
    uint32_t flt_sz;
    uint32_t file_off;
    uint32_t file_sz;
} RcofHdr;

typedef struct __attribute__((packed)) {
    int32_t name_off;
    int32_t attr_num;
    int32_t parent;
    int32_t prev;
    int32_t next;
    int32_t first_child;
    int32_t last_child;
} CxmlElem;

typedef struct __attribute__((packed)) {
    uint32_t name_off;
    uint32_t type;
    uint32_t val;
    uint32_t size;
} CxmlAttr;

typedef struct __attribute__((packed)) {
    int32_t  entity_off;
    uint32_t idhash;
} IdHashEnt;

static uint32_t align16(uint32_t v) { return (v + 15U) & ~15U; }

static uint16_t rd16(const uint8_t *p) { return (uint16_t)p[0] | ((uint16_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static const char *rco_str(const uint8_t *buf, const RcofHdr *h, uint32_t off) {
    if (off >= h->str_sz) return "";
    const char *s = (const char *)(buf + h->str_off + off);
    uint32_t max_len = h->str_sz - off;
    if (sceClibStrnlen(s, max_len) >= max_len) return "";
    return s;
}

static int valid_rcof_hdr(const RcofHdr *h, uint32_t fsize) {
    uint64_t fs = (uint64_t)fsize;
    if (fs < sizeof(RcofHdr) || memcmp(h->magic, "RCOF", 4) != 0) return 0;
    if ((uint64_t)h->tree_off + (uint64_t)h->tree_sz > fs) return 0;
    if ((uint64_t)h->id_off   + (uint64_t)h->id_sz   > fs) return 0;
    if ((uint64_t)h->idh_off  + (uint64_t)h->idh_sz  > fs) return 0;
    if ((uint64_t)h->str_off  + (uint64_t)h->str_sz  > fs) return 0;
    if ((uint64_t)h->wstr_off + (uint64_t)h->wstr_sz > fs) return 0;
    if ((uint64_t)h->hash_off + (uint64_t)h->hash_sz > fs) return 0;
    if ((uint64_t)h->int_off  + (uint64_t)h->int_sz  > fs) return 0;
    if ((uint64_t)h->flt_off  + (uint64_t)h->flt_sz  > fs) return 0;
    if ((uint64_t)h->file_off + (uint64_t)h->file_sz > fs) return 0;
    return 1;
}

static int valid_elem_off(const uint8_t *tree, uint32_t tree_sz, int32_t off) {
    if (off < 0 || (uint64_t)(uint32_t)off + sizeof(CxmlElem) > (uint64_t)tree_sz) return 0;
    const CxmlElem *e = (const CxmlElem *)(tree + off);
    if (e->attr_num < 0 || e->attr_num > 64) return 0;
    if ((uint64_t)(uint32_t)off + sizeof(CxmlElem) + (uint64_t)(uint32_t)e->attr_num * sizeof(CxmlAttr) > (uint64_t)tree_sz) return 0;
    return 1;
}

static uint32_t elem_byte_size(const uint8_t *tree, int32_t off) {
    const CxmlElem *e = (const CxmlElem *)(tree + off);
    return (uint32_t)(sizeof(CxmlElem) + (uint32_t)e->attr_num * sizeof(CxmlAttr));
}

/* Vertically flip a linear 8bpp GIM image in-place (preserving header & palette) */
static int flip_gim_vertical(uint8_t *gim, size_t gim_sz) {
    if (gim_sz < 64 || memcmp(gim, "MIG.00.1PSP", 11) != 0)
        return 0;

    size_t pos = 16;
    while (pos + 16 <= gim_sz) {
        uint16_t btype = rd16(gim + pos);
        uint32_t bsz   = rd32(gim + pos + 4);
        if (btype == 0x04 && pos + 64 <= gim_sz) {
            const uint8_t *ih = gim + pos + 16;
            uint16_t order  = rd16(ih + 6);
            uint16_t width  = rd16(ih + 8);
            uint16_t height = rd16(ih + 10);
            uint16_t bpp    = rd16(ih + 12);
            uint16_t pitch  = rd16(ih + 14);
            uint32_t f_start = rd32(ih + 28);
            if (order != 0 || bpp != 8 || height < 2 || width == 0)
                return 0;
            uint32_t stride = pitch ? (((width + pitch - 1U) / pitch) * pitch) : width;
            size_t pix_off = pos + 16 + f_start;
            if (pix_off + (size_t)stride * height > gim_sz)
                return 0;

            uint8_t *row_tmp = (uint8_t *)malloc(stride);
            if (!row_tmp) return 0;
            for (uint32_t y = 0; y < height / 2U; y++) {
                uint8_t *top = gim + pix_off + (size_t)y * stride;
                uint8_t *bot = gim + pix_off + (size_t)(height - 1U - y) * stride;
                memcpy(row_tmp, top, stride);
                memcpy(top, bot, stride);
                memcpy(bot, row_tmp, stride);
            }
            free(row_tmp);
            return 1;
        }
        if (bsz == 0) break;
        pos += (btype == 2 || btype == 3) ? 16 : bsz;
    }
    return 0;
}

static int find_download_btn(const uint8_t *buf, const RcofHdr *h, int32_t off, int depth) {
    if (depth > 24 || !valid_elem_off(buf + h->tree_off, h->tree_sz, off))
        return -1;
    const uint8_t *tree = buf + h->tree_off;
    const CxmlElem *e = (const CxmlElem *)(tree + off);
    const char *tag = rco_str(buf, h, (uint32_t)e->name_off);
    if (strcmp(tag, "image_button") == 0) {
        const CxmlAttr *attrs = (const CxmlAttr *)(tree + off + sizeof(CxmlElem));
        for (int32_t i = 0; i < e->attr_num; i++) {
            if (strcmp(rco_str(buf, h, attrs[i].name_off), "id") == 0 && attrs[i].type == 5) {
                uint32_t hoff = attrs[i].val * 4U;
                if (hoff + 4U <= h->hash_sz && rd32(buf + h->hash_off + hoff) == HASH_BTN_DOWNLOAD)
                    return off;
            }
        }
    }
    int32_t c = e->first_child;
    int guard = 0;
    while (c >= 0 && guard++ < 256) {
        if (!valid_elem_off(tree, h->tree_sz, c)) break;
        int r = find_download_btn(buf, h, c, depth + 1);
        if (r >= 0) return r;
        c = ((const CxmlElem *)(tree + c))->next;
    }
    return -1;
}

static int check_cached_rco_valid(const char *expected_ver) {
    SceUID vfd = sceIoOpen(PATCHED_VER_PATH, SCE_O_RDONLY, 0);
    if (vfd < 0) return 0;
    char vbuf[80];
    int vn = sceIoRead(vfd, vbuf, sizeof(vbuf) - 1);
    sceIoClose(vfd);
    if (vn <= 0) return 0;
    vbuf[vn] = '\0';
    if (vn != (int)strlen(expected_ver) + 9) return 0;

    SceUID rfd = sceIoOpen(PATCHED_RCO_PATH, SCE_O_RDONLY, 0);
    if (rfd < 0) return 0;
    SceOff rsz = sceIoLseek(rfd, 0, SCE_SEEK_END);
    sceIoLseek(rfd, 0, SCE_SEEK_SET);
    RcofHdr ch;
    int ok = (rsz >= (SceOff)sizeof(RcofHdr) && rsz <= 512 * 1024 &&
              sceIoRead(rfd, &ch, sizeof(ch)) == (int)sizeof(ch) &&
              valid_rcof_hdr(&ch, (uint32_t)rsz));
    uint32_t crc = (uint32_t)crc32(0L, (const Bytef *)&ch, ok ? sizeof(ch) : 0);
    uint8_t chunk[2048];
    SceOff remaining = rsz - sizeof(ch);
    while (ok && remaining > 0) {
        int n = remaining < (SceOff)sizeof(chunk) ? (int)remaining : (int)sizeof(chunk);
        if (sceIoRead(rfd, chunk, n) != n) { ok = 0; break; }
        crc = (uint32_t)crc32(crc, chunk, n);
        remaining -= n;
    }
    sceIoClose(rfd);
    char actual[80];
    sceClibSnprintf(actual, sizeof(actual), "%s:%08X", expected_ver, crc);
    return ok && !strcmp(vbuf, actual);
}

int vcs_ensure_patched_rco(char *out_path, size_t out_cap) {
    sceClibSnprintf(out_path, out_cap, "%s", SRC_RCO_PATH);

    SceUID fd = sceIoOpen(SRC_RCO_PATH, SCE_O_RDONLY, 0);
    if (fd < 0) return 0;
    SceOff fsize = sceIoLseek(fd, 0, SCE_SEEK_END);
    sceIoLseek(fd, 0, SCE_SEEK_SET);
    if (fsize < (SceOff)sizeof(RcofHdr) || fsize > 256 * 1024) {
        sceIoClose(fd);
        return 0;
    }

    uint8_t *src = (uint8_t *)malloc((size_t)fsize);
    if (!src) { sceIoClose(fd); return 0; }
    if (sceIoRead(fd, src, (SceSize)fsize) != (int)fsize) {
        free(src);
        sceIoClose(fd);
        return 0;
    }
    sceIoClose(fd);

    uint32_t src_crc = (uint32_t)crc32(0L, src, (uInt)fsize);
    char ver_sig[64];
    sceClibSnprintf(ver_sig, sizeof(ver_sig), "%s:%u:%08X", RCO_PATCH_VER, (unsigned)fsize, src_crc);

    /* Fast path: reuse cached patched RCO only if source size + CRC32 + header all match */
    if (check_cached_rco_valid(ver_sig)) {
        free(src);
        sceClibSnprintf(out_path, out_cap, "%s", PATCHED_RCO_PATH);
        return 1;
    }

    const RcofHdr *sh = (const RcofHdr *)src;
    if (!valid_rcof_hdr(sh, (uint32_t)fsize)) {
        free(src);
        return 0;
    }

    /* 1. Locate style_image_button (0x4F0120AC), arrow texture (0xF9CE559E), and Download image_button */
    int32_t style_off = -1, tex_off = -1;
    uint32_t style_idh_off = 0, tex_idh_off = 0;
    for (uint32_t o = 0; o + sizeof(IdHashEnt) <= sh->idh_sz; o += sizeof(IdHashEnt)) {
        const IdHashEnt *ie = (const IdHashEnt *)(src + sh->idh_off + o);
        if (ie->idhash == IDH_STYLE_BTN) { style_off = ie->entity_off; style_idh_off = o; }
        if (ie->idhash == IDH_TEX_ARROW) { tex_off   = ie->entity_off; tex_idh_off   = o; }
    }
    int32_t dl_btn_off = find_download_btn(src, sh, 0, 0);
    const uint8_t *stree = src + sh->tree_off;
    if (!valid_elem_off(stree, sh->tree_sz, style_off) ||
        !valid_elem_off(stree, sh->tree_sz, tex_off) ||
        !valid_elem_off(stree, sh->tree_sz, dl_btn_off)) {
        free(src);
        return 0;
    }

    /* 2. Extract, decompress, flip vertically, and re-compress the 40x66 arrow GIM */
    const CxmlElem *tex_el = (const CxmlElem *)(stree + tex_off);
    if (!valid_elem_off(stree, sh->tree_sz, tex_el->parent)) { free(src); return 0; }
    const CxmlAttr *tex_at = (const CxmlAttr *)(stree + tex_off + sizeof(CxmlElem));
    uint32_t gim_file_off = 0, gim_file_sz = 0, gim_orig_sz = 0;
    for (int32_t i = 0; i < tex_el->attr_num; i++) {
        const char *an = rco_str(src, sh, tex_at[i].name_off);
        if (strcmp(an, "src") == 0 && tex_at[i].type == 8) {
            gim_file_off = tex_at[i].val;
            gim_file_sz  = tex_at[i].size;
        } else if (strcmp(an, "origsize") == 0 && tex_at[i].type == 1) {
            gim_orig_sz = tex_at[i].val;
        }
    }
    if (gim_file_sz == 0 || gim_orig_sz == 0 || gim_orig_sz > 32768 ||
        gim_file_off > sh->file_sz || gim_file_sz > sh->file_sz - gim_file_off) {
        free(src);
        return 0;
    }

    uint8_t *gim_dec = (uint8_t *)malloc(gim_orig_sz);
    if (!gim_dec) { free(src); return 0; }
    uLongf dec_len = gim_orig_sz;
    if (uncompress(gim_dec, &dec_len, src + sh->file_off + gim_file_off, gim_file_sz) != Z_OK ||
        !flip_gim_vertical(gim_dec, (size_t)dec_len)) {
        free(gim_dec);
        free(src);
        return 0;
    }

    uLongf comp_cap = compressBound(dec_len);
    uint8_t *gim_comp = (uint8_t *)malloc(comp_cap);
    if (!gim_comp) { free(gim_dec); free(src); return 0; }
    if (compress(gim_comp, &comp_cap, gim_dec, dec_len) != Z_OK) {
        free(gim_comp);
        free(gim_dec);
        free(src);
        return 0;
    }
    free(gim_dec);

    /* 3. Compute cloned tree nodes sizes (require <= 8 leaf children; else safely fall back to vs0:) */
    uint32_t tex_node_sz   = elem_byte_size(stree, tex_off);
    uint32_t style_node_sz = elem_byte_size(stree, style_off);
    const CxmlElem *style_el = (const CxmlElem *)(stree + style_off);
    if (!valid_elem_off(stree, sh->tree_sz, style_el->parent)) {
        free(gim_comp);
        free(src);
        return 0;
    }

    int32_t child_offs[8];
    uint32_t child_szs[8];
    int n_children = 0;
    uint32_t total_child_sz = 0;
    for (int32_t c = style_el->first_child; c >= 0; ) {
        if (n_children >= 8 || !valid_elem_off(stree, sh->tree_sz, c)) {
            free(gim_comp);
            free(src);
            return 0;
        }
        const CxmlElem *ce = (const CxmlElem *)(stree + c);
        if (ce->first_child >= 0) { /* Unexpected nested grandchild -> safely fall back */
            free(gim_comp);
            free(src);
            return 0;
        }
        child_offs[n_children] = c;
        child_szs[n_children]  = elem_byte_size(stree, c);
        total_child_sz += child_szs[n_children];
        n_children++;
        c = ce->next;
    }

    uint32_t new_tex_tree_off   = sh->tree_sz;
    uint32_t new_style_tree_off = new_tex_tree_off + tex_node_sz;
    uint32_t new_tree_sz        = new_style_tree_off + style_node_sz + total_child_sz;

    uint32_t new_idh_tex_off   = sh->idh_sz;
    uint32_t new_idh_style_off = sh->idh_sz + 8U;
    uint32_t new_idh_sz        = sh->idh_sz + 16U;

    uint32_t new_gim_file_off  = align16(sh->file_sz);
    uint32_t new_file_sz       = align16(new_gim_file_off + (uint32_t)comp_cap);

    /* 4. Lay out all 16-byte aligned sections in the output RCO buffer */
    RcofHdr dh = *sh;
    dh.tree_off = align16(sizeof(RcofHdr));
    dh.tree_sz  = new_tree_sz;
    dh.id_off   = align16(dh.tree_off + dh.tree_sz);
    dh.idh_off  = align16(dh.id_off   + dh.id_sz);
    dh.idh_sz   = new_idh_sz;
    dh.str_off  = align16(dh.idh_off  + dh.idh_sz);
    dh.wstr_off = align16(dh.str_off  + dh.str_sz);
    dh.hash_off = align16(dh.wstr_off + dh.wstr_sz);
    dh.int_off  = align16(dh.hash_off + dh.hash_sz);
    dh.flt_off  = align16(dh.int_off  + dh.int_sz);
    dh.file_off = align16(dh.flt_off  + dh.flt_sz);
    dh.file_sz  = new_file_sz;

    uint32_t out_total = dh.file_off + dh.file_sz;
    uint8_t *dst = (uint8_t *)calloc(1, out_total);
    if (!dst) { free(gim_comp); free(src); return 0; }

    memcpy(dst, &dh, sizeof(dh));
    memcpy(dst + dh.tree_off, src + sh->tree_off, sh->tree_sz);
    memcpy(dst + dh.id_off,   src + sh->id_off,   sh->id_sz);
    memcpy(dst + dh.idh_off,  src + sh->idh_off,  sh->idh_sz);
    memcpy(dst + dh.str_off,  src + sh->str_off,  sh->str_sz);
    if (sh->wstr_sz) memcpy(dst + dh.wstr_off, src + sh->wstr_off, sh->wstr_sz);
    memcpy(dst + dh.hash_off, src + sh->hash_off, sh->hash_sz);
    memcpy(dst + dh.int_off,  src + sh->int_off,  sh->int_sz);
    memcpy(dst + dh.flt_off,  src + sh->flt_off,  sh->flt_sz);
    extern void vcs_sample_memory(const char *stage);
    vcs_sample_memory("RCO");
    memcpy(dst + dh.file_off, src + sh->file_off, sh->file_sz);
    memcpy(dst + dh.file_off + new_gim_file_off, gim_comp, (size_t)comp_cap);

    uint8_t *dtree = dst + dh.tree_off;

    /* 5. Append cloned <texture> and link into <texturetable> */
    int32_t textbl_off = tex_el->parent;
    int32_t stbl_off   = style_el->parent;
    const CxmlElem *stextbl = (const CxmlElem *)(stree + textbl_off);
    const CxmlElem *sstbl   = (const CxmlElem *)(stree + stbl_off);
    if ((stextbl->last_child >= 0 && !valid_elem_off(stree, sh->tree_sz, stextbl->last_child)) ||
        (sstbl->last_child   >= 0 && !valid_elem_off(stree, sh->tree_sz, sstbl->last_child))) {
        free(dst); free(gim_comp); free(src);
        return 0;
    }

    memcpy(dtree + new_tex_tree_off, stree + tex_off, tex_node_sz);
    CxmlElem *ntex = (CxmlElem *)(dtree + new_tex_tree_off);
    CxmlElem *textbl = (CxmlElem *)(dtree + textbl_off);
    int32_t old_tex_last = textbl->last_child;
    ntex->parent      = textbl_off;
    ntex->prev        = old_tex_last;
    ntex->next        = -1;
    ntex->first_child = -1;
    ntex->last_child  = -1;
    if (old_tex_last >= 0) ((CxmlElem *)(dtree + old_tex_last))->next = (int32_t)new_tex_tree_off;
    textbl->last_child = (int32_t)new_tex_tree_off;

    CxmlAttr *ntex_at = (CxmlAttr *)(dtree + new_tex_tree_off + sizeof(CxmlElem));
    for (int32_t i = 0; i < ntex->attr_num; i++) {
        const char *an = rco_str(src, sh, ntex_at[i].name_off);
        if (strcmp(an, "id") == 0 && ntex_at[i].type == 11) {
            ntex_at[i].val = new_idh_tex_off;
        } else if (strcmp(an, "src") == 0 && ntex_at[i].type == 8) {
            ntex_at[i].val  = new_gim_file_off;
            ntex_at[i].size = (uint32_t)comp_cap;
        }
    }

    /* 6. Append cloned <style_image_button> + its children and link into <styletable> */
    memcpy(dtree + new_style_tree_off, stree + style_off, style_node_sz);
    CxmlElem *nst = (CxmlElem *)(dtree + new_style_tree_off);
    CxmlElem *stbl = (CxmlElem *)(dtree + stbl_off);
    int32_t old_st_last = stbl->last_child;
    nst->parent = stbl_off;
    nst->prev   = old_st_last;
    nst->next   = -1;
    if (old_st_last >= 0) ((CxmlElem *)(dtree + old_st_last))->next = (int32_t)new_style_tree_off;
    stbl->last_child = (int32_t)new_style_tree_off;

    CxmlAttr *nst_at = (CxmlAttr *)(dtree + new_style_tree_off + sizeof(CxmlElem));
    for (int32_t i = 0; i < nst->attr_num; i++) {
        if (strcmp(rco_str(src, sh, nst_at[i].name_off), "id") == 0 && nst_at[i].type == 11) {
            nst_at[i].val = new_idh_style_off;
        }
    }

    uint32_t cur_child_off = new_style_tree_off + style_node_sz;
    uint32_t new_child_offs[8];
    for (int i = 0; i < n_children; i++) {
        new_child_offs[i] = cur_child_off;
        memcpy(dtree + cur_child_off, stree + child_offs[i], child_szs[i]);
        cur_child_off += child_szs[i];
    }
    nst->first_child = (n_children > 0) ? (int32_t)new_child_offs[0] : -1;
    nst->last_child  = (n_children > 0) ? (int32_t)new_child_offs[n_children - 1] : -1;

    for (int i = 0; i < n_children; i++) {
        CxmlElem *ce = (CxmlElem *)(dtree + new_child_offs[i]);
        ce->parent      = (int32_t)new_style_tree_off;
        ce->prev        = (i > 0) ? (int32_t)new_child_offs[i - 1] : -1;
        ce->next        = (i + 1 < n_children) ? (int32_t)new_child_offs[i + 1] : -1;
        ce->first_child = -1;
        ce->last_child  = -1;

        CxmlAttr *cat = (CxmlAttr *)(dtree + new_child_offs[i] + sizeof(CxmlElem));
        for (int32_t a = 0; a < ce->attr_num; a++) {
            if (strcmp(rco_str(src, sh, cat[a].name_off), "texture0") == 0 &&
                cat[a].type == 12 && cat[a].val == tex_idh_off) {
                cat[a].val = new_idh_tex_off;
            }
        }
    }

    /* 7. Append 2 new IdHashEnt entries */
    IdHashEnt *ie_tex = (IdHashEnt *)(dst + dh.idh_off + new_idh_tex_off);
    ie_tex->entity_off = (int32_t)new_tex_tree_off;
    ie_tex->idhash     = NEW_IDH_TEX_DOWN;

    IdHashEnt *ie_st = (IdHashEnt *)(dst + dh.idh_off + new_idh_style_off);
    ie_st->entity_off = (int32_t)new_style_tree_off;
    ie_st->idhash     = NEW_IDH_STYLE_DOWN;

    /* 8. Point Download <image_button> style attr to our new cloned style */
    CxmlElem *dl_el = (CxmlElem *)(dtree + dl_btn_off);
    CxmlAttr *dl_at = (CxmlAttr *)(dtree + dl_btn_off + sizeof(CxmlElem));
    for (int32_t i = 0; i < dl_el->attr_num; i++) {
        if (strcmp(rco_str(src, sh, dl_at[i].name_off), "style") == 0 &&
            dl_at[i].type == 12 && dl_at[i].val == style_idh_off) {
            dl_at[i].val = new_idh_style_off;
        }
    }

    /* 9. Write patched RCO atomically to ux0:data/VitaCloudSave/online_storage_patched.rco */
    sceIoMkdir("ux0:data", 0777);
    sceIoMkdir("ux0:data/VitaCloudSave", 0777);
    const char *tmp_path = "ux0:data/VitaCloudSave/online_storage_patched.rco.tmp";
    SceUID ofd = sceIoOpen(tmp_path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    int wrote_ok = 0;
    if (ofd >= 0) {
        if (sceIoWrite(ofd, dst, out_total) == (int)out_total)
            wrote_ok = 1;
        if (sceIoClose(ofd) < 0) wrote_ok = 0;
        if (wrote_ok) {
            sceIoRemove(PATCHED_RCO_PATH);
            if (sceIoRename(tmp_path, PATCHED_RCO_PATH) < 0) {
                wrote_ok = 0;
            } else {
                SceUID vfd = sceIoOpen(PATCHED_VER_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
                if (vfd >= 0) {
                    char signature[80];
                    sceClibSnprintf(signature, sizeof(signature), "%s:%08X", ver_sig,
                                    (unsigned)crc32(0L, dst, out_total));
                    int len = (int)strlen(signature);
                    int written = sceIoWrite(vfd, signature, len);
                    if (sceIoClose(vfd) < 0 || written != len)
                        sceIoRemove(PATCHED_VER_PATH);
                }
            }
        } else {
            sceIoRemove(tmp_path);
        }
    }

    free(dst);
    free(gim_comp);
    free(src);

    if (wrote_ok) {
        sceClibSnprintf(out_path, out_cap, "%s", PATCHED_RCO_PATH);
        return 1;
    }
    return 0;
}
