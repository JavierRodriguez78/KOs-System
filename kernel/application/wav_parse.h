// wav_parse.h: finds the format and the sound data of a RIFF/WAVE file
// without reading the sound itself (#37). Used by playwav, and by the host
// tests (kernel/tests/wav). Plain C, no KOs calls: the caller gives a
// function that reads part of the file.
//
// A file is accepted only when all of this holds:
//   - "RIFF" <size> "WAVE"; the RIFF size fits in the file (else it is
//     truncated) and holds at least "WAVE";
//   - every chunk inside the RIFF size, each followed by a pad byte when its
//     size is odd; unknown chunks (LIST, fact, cue...) are skipped;
//   - one "fmt " chunk: PCM (1) or WAVE_FORMAT_EXTENSIBLE with the PCM
//     subformat, 16-bit samples, 1 or 2 channels, 44100 or 48000 Hz, and block
//     align and byte rate that agree with them;
//   - one "data" chunk, a whole number of frames.
// Anything else is an error with a short reason.

#ifndef KOS_WAV_PARSE_H
#define KOS_WAV_PARSE_H

// Reads up to len bytes at offset; returns the bytes read (fewer only at
// the end of the file) or -1
typedef int32_t (*wav_read_fn)(void* ctx, uint32_t offset, uint8_t* buf, uint32_t len);

typedef struct wav_info {
    uint32_t channels;          // 1 or 2
    uint32_t rate;              // 44100 or 48000
    uint32_t block_align;       // bytes per frame
    uint32_t data_offset;       // where the samples start in the file
    uint32_t data_bytes;
    uint32_t frames;            // data_bytes / block_align
    uint32_t extensible;        // fmt was WAVE_FORMAT_EXTENSIBLE
} wav_info_t;

enum {
    WAV_OK = 0,
    WAV_E_READ = -1,            // the file could not be read
    WAV_E_NOT_WAV = -2,         // not RIFF/WAVE
    WAV_E_TRUNCATED = -3,       // shorter than its own sizes say
    WAV_E_MALFORMED = -4,       // sizes or chunks that do not agree
    WAV_E_FORMAT = -5,          // a format playwav does not play
};

static uint32_t wav_le32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint32_t wav_le16(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static int wav_id(const uint8_t* p, const char* id) { return p[0] == id[0] && p[1] == id[1] && p[2] == id[2] && p[3] == id[3]; }

// The PCM subformat GUID of WAVE_FORMAT_EXTENSIBLE after its first two bytes
static const uint8_t wav_pcm_guid_tail[14] = { 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 };

static int32_t wav_parse(wav_read_fn read, void* ctx, uint32_t file_size, wav_info_t* out, const char** why) {
    uint8_t h[40];
    uint32_t riff_end, off, i;
    int have_fmt = 0, have_data = 0;
    const char* dummy;
    if (!why) why = &dummy;
    *why = "";
    for (i = 0; i < sizeof *out; ++i) ((uint8_t*)out)[i] = 0;

    if (file_size < 12) { *why = "shorter than a RIFF header"; return file_size >= 4 ? WAV_E_TRUNCATED : WAV_E_NOT_WAV; }
    if (read(ctx, 0, h, 12) != 12) { *why = "cannot read the header"; return WAV_E_READ; }
    if (!wav_id(h, "RIFF") || !wav_id(h + 8, "WAVE")) { *why = "not a RIFF/WAVE file"; return WAV_E_NOT_WAV; }
    if (wav_le32(h + 4) < 4) { *why = "RIFF size too small"; return WAV_E_MALFORMED; }
    if (wav_le32(h + 4) > file_size - 8) { *why = "the RIFF size is past the end of the file"; return WAV_E_TRUNCATED; }
    riff_end = 8 + wav_le32(h + 4);

    for (off = 12; off < riff_end;) {
        uint32_t size, end;
        if (riff_end - off < 8) { *why = "a chunk header past the RIFF size"; return WAV_E_MALFORMED; }
        if (read(ctx, off, h, 8) != 8) { *why = "cannot read a chunk header"; return WAV_E_READ; }
        size = wav_le32(h + 4);
        if (size > riff_end - off - 8) {
            // Past the end of the file: cut short. Only past the RIFF size:
            // the sizes do not agree
            if (size > file_size - off - 8) { *why = "a chunk is past the end of the file"; return WAV_E_TRUNCATED; }
            *why = "a chunk is past the RIFF size";
            return WAV_E_MALFORMED;
        }
        end = off + 8 + size;
        if (wav_id(h, "fmt ")) {
            uint32_t fmt, n = size < sizeof h ? size : (uint32_t)sizeof h;
            if (have_fmt) { *why = "two fmt chunks"; return WAV_E_MALFORMED; }
            if (size < 16) { *why = "fmt chunk too short"; return WAV_E_MALFORMED; }
            if (read(ctx, off + 8, h, n) != (int32_t)n) { *why = "cannot read the fmt chunk"; return WAV_E_READ; }
            fmt = wav_le16(h);
            out->channels = wav_le16(h + 2);
            out->rate = wav_le32(h + 4);
            out->block_align = wav_le16(h + 12);
            if (fmt == 0xFFFE) {                       // WAVE_FORMAT_EXTENSIBLE
                if (size < 40 || wav_le16(h + 16) < 22) { *why = "extensible fmt chunk too short"; return WAV_E_MALFORMED; }
                if (wav_le16(h + 24) != 1) { *why = "not PCM (extensible subformat)"; return WAV_E_FORMAT; }
                for (i = 0; i < 14; ++i)
                    if (h[26 + i] != wav_pcm_guid_tail[i]) { *why = "not PCM (extensible subformat)"; return WAV_E_FORMAT; }
                out->extensible = 1;            // fewer valid bits (h + 18) still play as 16-bit
            } else if (fmt != 1) {
                *why = "not PCM (compressed or float)"; return WAV_E_FORMAT;
            }
            if (wav_le16(h + 14) != 16) { *why = "only 16-bit samples are played"; return WAV_E_FORMAT; }
            if (out->channels != 1 && out->channels != 2) { *why = "only mono and stereo are played"; return WAV_E_FORMAT; }
            if (out->rate != 44100 && out->rate != 48000) { *why = "only 44100 and 48000 Hz are played"; return WAV_E_FORMAT; }
            if (out->block_align != out->channels * 2) { *why = "block align does not match the channels"; return WAV_E_MALFORMED; }
            if (wav_le32(h + 8) != out->rate * out->block_align) { *why = "byte rate does not match the rate"; return WAV_E_MALFORMED; }
            have_fmt = 1;
        } else if (wav_id(h, "data")) {
            if (have_data) { *why = "two data chunks"; return WAV_E_MALFORMED; }
            out->data_offset = off + 8;
            out->data_bytes = size;
            have_data = 1;
        }
        // An odd-sized chunk is followed by a pad byte. The last one may
        // leave it out (common): the loop ends all the same
        off = end + (size & 1);
    }
    if (!have_fmt) { *why = "no fmt chunk"; return WAV_E_MALFORMED; }
    if (!have_data) { *why = "no data chunk"; return WAV_E_MALFORMED; }
    if (out->data_bytes % out->block_align) { *why = "the data is not a whole number of frames"; return WAV_E_MALFORMED; }
    out->frames = out->data_bytes / out->block_align;
    return WAV_OK;
}

#endif
