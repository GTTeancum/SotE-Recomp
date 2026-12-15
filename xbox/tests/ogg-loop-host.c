/* Pass staged looping OGG paths as arguments. No decoded files are written. */
#include <assert.h>
#include <stdint.h>
#include "ogg_stream.h"

static uint64_t decode(stb_vorbis *d, unsigned begin, unsigned end) {
    short pcm[4096];
    uint64_t hash = 14695981039346656037ULL;
    unsigned pos = begin;
    while (!end || pos < end) {
        int frames = end && end - pos < 2048 ? (int)(end - pos) : 2048;
        int n = stb_vorbis_get_samples_short_interleaved(d, 2, pcm, frames * 2);
        for (int i = 0; i < n * 2; ++i)
            hash = (hash ^ (uint16_t)pcm[i]) * 1099511628211ULL;
        pos += n;
        if (n < frames) break;
    }
    assert(pos > begin && (!end || pos == end));
    return hash;
}

int main(int argc, char **argv) {
    assert(argc > 1);
    for (int i = 1; i < argc; ++i) {
        int error = 0;
        stb_vorbis *d = stb_vorbis_open_filename(argv[i], &error, NULL);
        assert(d);
        unsigned rate = stb_vorbis_get_info(d).sample_rate;
        unsigned begin = 0, end = 0;
        stb_vorbis_comment tags = stb_vorbis_get_comment(d);
        for (int j = 0; j < tags.comment_list_length; ++j) {
            const char *tag = tags.comment_list[j];
            if (!strncmp(tag, "LOOPSTART=", 10)) begin = strtoul(tag + 10, NULL, 10);
            if (!strncmp(tag, "LOOPEND=", 8)) end = strtoul(tag + 8, NULL, 10);
        }
        printf("%s [%u,%u)\n", argv[i], begin, end);
        fflush(stdout);
        if (begin) decode(d, 0, begin);
        uint64_t expected = decode(d, begin, end);
        error = stb_vorbis_get_error(d);
        assert(!error);
        int ok = ogg_restart(&d, argv[i], begin, rate, error);
        assert(ok);
        uint64_t actual = decode(d, begin, end);
        assert(actual == expected);
        ok = ogg_restart(&d, argv[i], begin, rate, VORBIS_seek_failed);
        assert(ok);
        actual = decode(d, begin, end);
        assert(actual == expected);
        stb_vorbis_close(d);
    }
}
