/* stb_vorbis reads individual packet bytes through get8. PDCLib takes a
   mutex on every fgetc, even on this worker's privately owned stream. Buffer
   sequential reads here and preserve the logical cursor for Vorbis seeks. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct {
    FILE *file;
    long base;
    unsigned pos, end;
    unsigned char data[32768];
} xb_ogg_input;
static xb_ogg_input *ogg_open(const char *path, const char *mode) {
    FILE *f = fopen(path, mode);
    if (!f)
        return NULL;
    xb_ogg_input *s = malloc(sizeof(*s));
    if (!s) {
        fclose(f);
        return NULL;
    }
    s->file = f;
    s->base = 0;
    s->pos = s->end = 0;
    return s;
}
static int ogg_close(xb_ogg_input *s) {
    int result = fclose(s->file);
    free(s);
    return result;
}
static int ogg_refill(xb_ogg_input *s) {
    s->base += s->end;
    s->pos = 0;
    s->end = fread(s->data, 1, sizeof(s->data), s->file);
    return s->end != 0;
}
static inline int ogg_byte(xb_ogg_input *s) {
    if (s->pos == s->end && !ogg_refill(s))
        return EOF;
    return s->data[s->pos++];
}
static size_t ogg_read(void *output, size_t size, size_t count, xb_ogg_input *s) {
    size_t done = 0, bytes = size * count;
    while (done < bytes) {
        if (s->pos == s->end && !ogg_refill(s))
            break;
        size_t n = s->end - s->pos;
        if (n > bytes - done)
            n = bytes - done;
        memcpy((char *)output + done, s->data + s->pos, n);
        done += n;
        s->pos += n;
    }
    return size ? done / size : 0;
}
static long ogg_tell(xb_ogg_input *s) { return s->base + s->pos; }
static int ogg_seek(xb_ogg_input *s, long offset, int origin) {
    if (origin == SEEK_SET && offset >= s->base && (unsigned)(offset - s->base) <= s->end) {
        s->pos = offset - s->base;
        return 0;
    }
    if (fseek(s->file, offset, origin))
        return -1;
    s->base = ftell(s->file);
    s->pos = s->end = 0;
    return s->base < 0 ? -1 : 0;
}
#define FILE xb_ogg_input
#define fopen ogg_open
#define fclose ogg_close
#define fgetc ogg_byte
#define fread ogg_read
#define ftell ogg_tell
#define fseek ogg_seek
#define STB_VORBIS_NO_PUSHDATA_API
#define STB_VORBIS_MAX_CHANNELS 2
#include "../../third_party/rt64/src/contrib/stb/stb_vorbis.c"
#undef fseek
#undef ftell
#undef fread
#undef fgetc
#undef fclose
#undef fopen
#undef FILE

/* A full-track loop only needs to rewind to the first audio page. Avoid
   the general seek's end-of-file scan. On a failed rewind, replace only
   the decoder, keeping the queued PCM and the mixer's read cursor live. */
static int ogg_restart(stb_vorbis **decoder, const char *path, unsigned begin,
                       unsigned rate, int error) {
    if (!error && (begin ? stb_vorbis_seek(*decoder, begin)
                         : stb_vorbis_seek_start(*decoder)))
        return 1;

    stb_vorbis_close(*decoder);
    *decoder = stb_vorbis_open_filename(path, &error, NULL);
    if (!*decoder || stb_vorbis_get_info(*decoder).sample_rate != rate)
        return 0;
    /* A fresh stream can also reach a tagged loop point sequentially
       when a file seek has failed. This runs on the decode worker. */
    while (begin) {
        int n = stb_vorbis_get_samples_float(*decoder, 0, NULL, begin > 2048 ? 2048 : (int)begin);
        if (n <= 0) return 0;
        begin -= (unsigned)n;
    }
    return 1;
}
