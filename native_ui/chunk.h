/* Chunked decoder state machine (strict CRLF) */
typedef struct {
    int      state;  /* 0=hex_len, 1=data, 2=post_data_crlf, 3=done */
    int      trailer;
    int      saw_cr; /* 1 after '\r', expecting '\n' */
    uint64_t rem;
    char     line[256];
    size_t   llen;
} ChunkDec;

static int chunk_feed(ChunkDec *cd, HttpRespSink *sink, const uint8_t *buf, size_t len) {
    size_t i = 0;
    while (i < len && cd->state != 3) {
        if (cd->state == 0) {
            char c = (char)buf[i++];
            if (cd->saw_cr) {
                if (c != '\n') return 0; /* CR must be followed by LF */
                cd->saw_cr = 0;
                cd->line[cd->llen] = '\0';
                if (cd->trailer) {
                    if (!cd->llen) cd->state = 3;
                    cd->llen = 0;
                    continue;
                }
                uint64_t sz = 0;
                int digits = 0;
                for (size_t k = 0; k < cd->llen; k++) {
                    char ch = cd->line[k];
                    if (ch == ';' || ch == ' ' || ch == '\t') break; /* chunk extension */
                    if (ch >= '0' && ch <= '9') { sz = (sz << 4) | (uint64_t)(ch - '0'); digits++; }
                    else if (ch >= 'a' && ch <= 'f') { sz = (sz << 4) | (uint64_t)(ch - 'a' + 10); digits++; }
                    else if (ch >= 'A' && ch <= 'F') { sz = (sz << 4) | (uint64_t)(ch - 'A' + 10); digits++; }
                    else return 0; /* illegal hex char */
                    if (sz > VCS_MAX_BYTES - sink->rx_bytes) return 0;
                }
                cd->llen = 0;
                if (digits == 0) return 0;
                if (sz == 0) {
                    cd->trailer = 1;
                } else {
                    cd->rem = sz;
                    cd->state = 1;
                }
            } else if (c == '\r') {
                cd->saw_cr = 1;
            } else if (c == '\n') {
                return 0; /* bare LF without CR rejected */
            } else {
                if (cd->llen + 1 >= sizeof(cd->line)) return 0;
                cd->line[cd->llen++] = c;
            }
        } else if (cd->state == 1) {
            size_t avail = len - i;
            size_t take  = ((uint64_t)avail < cd->rem) ? avail : (size_t)cd->rem;
            if (!sink_write(sink, buf + i, take))
                return 0;
            i += take;
            cd->rem -= take;
            if (cd->rem == 0) {
                cd->state  = 2;
                cd->saw_cr = 0;
            }
        } else if (cd->state == 2) {
            char c = (char)buf[i++];
            if (!cd->saw_cr) {
                if (c != '\r') return 0;
                cd->saw_cr = 1;
            } else {
                if (c != '\n') return 0;
                cd->saw_cr = 0;
                cd->state  = 0;
            }
        }
    }
    return 1;
}
