/*
 * open-bn: FLAC files to the audio of the Music channel (44.1 kHz, 16-bit, stereo PCM, as a CD track), for the
 * albums Get Media imports from a media server. The decoder is dr_flac (ref/dr_flac-0.13.5, public domain).
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DR_FLAC_IMPLEMENTATION
#define DR_FLAC_NO_SIMD
#define DR_FLAC_NO_OGG
#define DR_FLAC_NO_WCHAR
/* the PS2 build decodes noise with dr_flac's int64 prediction (ref/README.md) */
#define DRFLAC_NO_INT64_MATH
#include "dr_flac.h"

#include "bnflac.h"

#define FLAC_OUT_RATE 44100
#define FLAC_CHUNK 4096

/* Writes count stereo frames of out to f, in the byte order asked; returns 0, or -1. */
static int pcm_write(FILE *f, short *out, int count, int bigEndian)
{
	if (bigEndian) {
		unsigned char *b = (unsigned char *)out;
		int i;

		for (i = 0; i < count * 2; i++) {
			unsigned short v = (unsigned short)out[i];

			b[i * 2] = (unsigned char)(v >> 8);
			b[i * 2 + 1] = (unsigned char)v;
		}
	}
	return fwrite(out, 4, count, f) == (size_t)count ? 0 : -1;
}

static int s_rate;
static int s_bits;
static int s_channels;

void bnFlacLastFormat(int *rate, int *bits, int *channels)
{
	*rate = s_rate;
	*bits = s_bits;
	*channels = s_channels;
}

int bnFlacToPcm(const char *src, const char *dst, int bigEndian, unsigned *frames)
{
	drflac *flac;
	FILE *f;
	short *in;
	short *out;
	int channels;
	unsigned rate;
	unsigned written = 0;
	/* the resampler: the next output frame is at input frame pos + frac / FLAC_OUT_RATE; prev is the input frame
	   before the chunk */
	int prevL = 0;
	int prevR = 0;
	int havePrev = 0;
	unsigned frac = 0;
	int ret = 0;

	flac = drflac_open_file(src, 0);
	if (flac == 0)
		return BNFLAC_ERR_FORMAT;
	channels = flac->channels;
	rate = flac->sampleRate;
	s_rate = rate;
	s_bits = flac->bitsPerSample;
	s_channels = channels;
	if (channels < 1 || rate < 8000 || rate > 192000) {
		drflac_close(flac);
		return BNFLAC_ERR_FORMAT;
	}
	f = fopen(dst, "wb");
	if (f == 0) {
		drflac_close(flac);
		return BNFLAC_ERR_WRITE;
	}
	in = (short *)malloc(FLAC_CHUNK * (channels < 2 ? 2 : channels) * sizeof(short));
	/* at most FLAC_CHUNK * 44100 / 8000 + 1 frames out of a chunk */
	out = (short *)malloc((FLAC_CHUNK * 6 + 8) * 2 * sizeof(short));
	if (in == 0 || out == 0) {
		ret = BNFLAC_ERR_WRITE;
	} else {
		for (;;) {
			int n = (int)drflac_read_pcm_frames_s16(flac, FLAC_CHUNK, in);
			int count = 0;
			int i;

			if (n <= 0)
				break;
			if (channels == 1) {
				/* mono: the same on both sides */
				for (i = n - 1; i >= 0; i--)
					in[i * 2] = in[i * 2 + 1] = in[i];
			} else if (channels > 2) {
				/* only the front left and right */
				for (i = 0; i < n; i++) {
					in[i * 2] = in[i * channels];
					in[i * 2 + 1] = in[i * channels + 1];
				}
			}
			if (rate == FLAC_OUT_RATE) {
				memcpy(out, in, n * 4);
				count = n;
			} else {
				/* linear: input frames -1 (prev) .. n-1 of this chunk */
				for (;;) {
					int pos = (int)(frac / FLAC_OUT_RATE) - (havePrev ? 1 : 0);
					/* the fraction in 1/32768 (no 64-bit math per sample) */
					int t = (int)(frac % FLAC_OUT_RATE) * 32768 / FLAC_OUT_RATE;
					int aL;
					int aR;
					int bL;
					int bR;

					if (pos + 1 >= n)
						break;
					if (pos < 0) {
						aL = prevL;
						aR = prevR;
					} else {
						aL = in[pos * 2];
						aR = in[pos * 2 + 1];
					}
					bL = in[(pos + 1) * 2];
					bR = in[(pos + 1) * 2 + 1];
					out[count * 2] = (short)(aL + (((bL - aL) * t) >> 15));
					out[count * 2 + 1] = (short)(aR + (((bR - aR) * t) >> 15));
					count++;
					frac += rate;
				}
				/* carry on from the last frame of the chunk */
				frac -= (unsigned)(n - (havePrev ? 0 : 1)) * FLAC_OUT_RATE;
				prevL = in[(n - 1) * 2];
				prevR = in[(n - 1) * 2 + 1];
				havePrev = 1;
			}
			if (count > 0 && pcm_write(f, out, count, bigEndian) != 0) {
				ret = BNFLAC_ERR_WRITE;
				break;
			}
			written += count;
		}
	}
	free(in);
	free(out);
	drflac_close(flac);
	if (fclose(f) != 0 && ret == 0)
		ret = BNFLAC_ERR_WRITE;
	if (ret == 0 && written == 0)
		ret = BNFLAC_ERR_FORMAT;
	if (ret != 0)
		remove(dst);
	if (frames != 0)
		*frames = written;
	return ret;
}
