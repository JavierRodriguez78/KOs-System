/* Ogg Vorbis decoding for KOs programs (#38), by blocks, from any reader.
 *
 * The program gives a function that reads bytes of the file at an offset;
 * the decoder reads the file one Ogg page at a time and returns 16-bit
 * interleaved PCM. Its memory is fixed and static (see VD_* below): the
 * size of the file does not matter.
 *
 * Every page is checked before its packets are decoded: capture pattern,
 * version, CRC, one logical stream (serial number) and no page missing
 * (sequence numbers). A file that fails any check, ends before its last
 * page or holds data stb_vorbis refuses stops with an error code and a
 * reason; nothing is played from a page that failed. Packets are decoded
 * by stb_vorbis (public domain, application/ogg/stb_vorbis.c, unmodified).
 *
 * Only plain C types here, so programs that include KOs's libc headers can
 * include it too. One decoder per program (the state is static). */
#ifndef KOS_OGG_VORBIS_DEC_H
#define KOS_OGG_VORBIS_DEC_H

#ifdef __cplusplus
extern "C" {
#endif

/* Reads up to len bytes at offset; returns the bytes read (0 at the end),
   or a negative number on an error. */
typedef int (*vd_read_fn)(void* ctx, unsigned offset, unsigned char* buf, unsigned len);

enum {
    VD_OK          =  0,   /* frames were returned */
    VD_END         =  1,   /* the end of the stream (its last page) */
    VD_E_READ      = -1,   /* the reader failed */
    VD_E_NOT_OGG   = -2,   /* no Ogg page at the start */
    VD_E_NOT_VORBIS= -3,   /* Ogg, but its first stream is not Vorbis */
    VD_E_CORRUPT   = -4,   /* a page or packet is damaged (why says which) */
    VD_E_TRUNCATED = -5,   /* the file ends before the stream's last page */
    VD_E_TOO_BIG   = -6,   /* headers or a packet larger than the window */
    VD_E_NO_MEMORY = -7,   /* the setup needs more than VD_DECODER_BYTES */
    VD_E_STATE     = -8    /* called before vd_open, or after an error */
};

/* Fixed memory: the window holds whole pages (the three headers must fit
   in it together; a page is at most 65307 bytes) and the decoder's tables
   come from a static block. */
#define VD_WINDOW_BYTES   (192u * 1024u)
#define VD_DECODER_BYTES  (512u * 1024u)
/* Most frames one decoded packet gives (half the largest Vorbis block) */
#define VD_MAX_PACKET_FRAMES 4096

typedef struct vd_info {
    unsigned rate;               /* frames per second */
    int      channels;           /* 1.. 255 (KOs plays 1 or 2) */
    unsigned setup_bytes;        /* decoder memory used by the setup */
    unsigned temp_bytes;         /* decoder memory used while decoding */
    unsigned header_bytes;       /* bytes of the file the headers take */
    char     title[64];          /* TITLE= comment, "" if none */
    char     artist[64];         /* ARTIST= comment, "" if none */
    char     vendor[64];         /* the encoder's vendor string */
} vd_info;

/* Reads the headers. On an error returns it, sets *why to a reason and
   leaves nothing open. */
int vd_open(vd_read_fn read, void* ctx, unsigned file_size, vd_info* info, const char** why);

/* Up to max_frames frames (max_frames >= 1) into out, interleaved 16-bit,
   info.channels samples per frame. Returns VD_OK with *frames > 0, VD_END
   with *frames == 0 at the end, or an error (and *why). After VD_END or an
   error, only vd_close is valid. */
int vd_decode(short* out, int max_frames, int* frames, const char** why);

/* Bytes of the file read so far (pages checked and given to the decoder). */
unsigned vd_file_offset(void);

/* Peak use of the decoder's static block. */
unsigned vd_memory_used(void);

void vd_close(void);

#ifdef __cplusplus
}
#endif

#endif
