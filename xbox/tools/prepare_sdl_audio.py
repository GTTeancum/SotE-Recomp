"""Build a private Xbox variant of the installed SDL converter."""
from pathlib import Path
import sys

source = Path(sys.argv[1]).read_text()

def insert(anchor, addition):
    global source
    if source.count(anchor) != 1:
        raise SystemExit(f"Unrecognized SDL resampler at {anchor}")
    source = source.replace(anchor, anchor + addition)

insert("static float *ResamplerFilterDifference = NULL;",
       '\n#include "stereo_resample.h"\n'
       '_Static_assert(RESAMPLER_ZERO_CROSSINGS + 1 == XB_AUDIO_TAPS, "SDL filter width");\n')
insert("kaiser_and_sinc(ResamplerFilter, ResamplerFilterDifference, RESAMPLER_FILTER_SIZE, beta);",
       "\n        xb_prepare_stereo_filter(ResamplerFilter, ResamplerFilterDifference, "
       "RESAMPLER_SAMPLES_PER_ZERO_CROSSING, RESAMPLER_FILTER_SIZE);")
insert("    double outtime = 0.0;\n    int i, j, chan;",
       "\n    if (chans == 2 && inrate == 22050 && outrate == 48000 && outframes <= XB_AUDIO_FRAMES)\n"
       "        return xb_resample_stereo(lpadding, rpadding, inbuf, inframes, paddinglen, dst, outframes);")
Path(sys.argv[2]).write_text("/* Xbox build: cached SDL stereo filter coefficients. */\n" + source)

# Read and mix normal cached RAM, then write the finished block to the WC DMA
# buffer once. Reading back each individual WC sample stalls the Pentium III.
driver = Path(sys.argv[1]).parent / "xbox"
output = Path(sys.argv[2]).parent
header = (driver / "SDL_xboxaudio.h").read_text()
assert header.count("#define BUFFER_COUNT 2") == 1
(output / "sote_xboxaudio.h").write_text("/* Modified for SotE: shared DMA queue geometry. */\n" +
    header.replace("#define BUFFER_COUNT 2", '#include "audio_queue.h"\n#define BUFFER_COUNT XB_DMA_BLOCKS'))
source = (driver / "SDL_xboxaudio.c").read_text()
source = source.replace('#include "SDL_xboxaudio.h"', '#include "sote_xboxaudio.h"')
insert("#define SAMPLE_FRAME_COUNT 1024", """
static short mix_buffer[SAMPLE_FRAME_COUNT * 2];
void xb_submit_output(short* samples, unsigned char* dma, unsigned bytes);
""")
source = source.replace("#define SAMPLE_FRAME_COUNT 1024", "#define SAMPLE_FRAME_COUNT XB_DMA_FRAMES")
anchor = "return _this->hidden->buffers[_this->hidden->next_buffer];"
assert source.count(anchor) == 1
source = source.replace(anchor, "return (Uint8*)mix_buffer;")
# Hand the cached block and its DMA slot to the same owner. Only the
# completion of the corresponding descriptor can release the slot.
anchor = "XAudioProvideSamples(_this->hidden->buffers[_this->hidden->next_buffer], _this->spec.size, FALSE);"
assert source.count(anchor) == 1
source = source.replace(anchor, "xb_submit_output(mix_buffer, _this->hidden->buffers[_this->hidden->next_buffer], _this->spec.size);")
(output / "sote_xboxaudio.c").write_text("/* Modified for SotE: cached 48 kHz mixer. */\n" + source)
