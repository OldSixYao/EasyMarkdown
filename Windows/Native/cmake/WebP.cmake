# WebP 1.6.0 decoder and container reader, without encoder, muxer, or command-line tools.
set(webp_decode_sources
    dec/alpha_dec.c dec/buffer_dec.c dec/frame_dec.c dec/idec_dec.c dec/io_dec.c
    dec/quant_dec.c dec/tree_dec.c dec/vp8_dec.c dec/vp8l_dec.c dec/webp_dec.c
    demux/demux.c
    dsp/alpha_processing.c dsp/cpu.c dsp/dec.c dsp/dec_clip_tables.c dsp/filters.c
    dsp/lossless.c dsp/rescaler.c dsp/upsampling.c dsp/yuv.c
    utils/bit_reader_utils.c utils/color_cache_utils.c utils/filters_utils.c
    utils/huffman_utils.c utils/palette.c utils/quant_levels_dec_utils.c
    utils/random_utils.c utils/rescaler_utils.c utils/thread_utils.c utils/utils.c)

# These are the decoder SIMD files from src/dsp/Makefile.am. Upstream chooses
# entry points after checking CPU features. No process-wide ISA flag is set.
list(APPEND webp_decode_sources
    dsp/alpha_processing_sse2.c dsp/dec_sse2.c dsp/filters_sse2.c dsp/lossless_sse2.c
    dsp/rescaler_sse2.c dsp/upsampling_sse2.c dsp/yuv_sse2.c
    dsp/alpha_processing_sse41.c dsp/dec_sse41.c dsp/lossless_sse41.c
    dsp/upsampling_sse41.c dsp/yuv_sse41.c dsp/lossless_avx2.c)
list(TRANSFORM webp_decode_sources PREPEND "${webp_source}/src/")

add_library(EasyMarkdownWebP STATIC ${webp_decode_sources})
target_include_directories(EasyMarkdownWebP PRIVATE "${webp_source}")
target_include_directories(EasyMarkdownWebP SYSTEM INTERFACE "${webp_source}/src")
set_target_properties(EasyMarkdownWebP PROPERTIES C_STANDARD 17 C_STANDARD_REQUIRED ON)
