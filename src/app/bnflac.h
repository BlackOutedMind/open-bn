/*
 * open-bn: FLAC to the PCM of the Music channel (bnflac.c).
 */
#ifndef BNFLAC_H
#define BNFLAC_H

#ifdef __cplusplus
extern "C" {
#endif

#define BNFLAC_ERR_FORMAT -1 /* not a FLAC file the decoder reads */
#define BNFLAC_ERR_WRITE -2 /* dst could not be written */

/* Decodes the FLAC file src into dst as 44.1 kHz 16-bit stereo PCM (resampled, mono doubled, more channels cut to
   the front two), little-endian or bigEndian; *frames gets the number of stereo frames written. Returns 0, or
   BNFLAC_ERR_*. */
int bnFlacToPcm(const char *src, const char *dst, int bigEndian, unsigned *frames);
/* The sample rate, bits per sample and channels of the file bnFlacToPcm opened last. */
void bnFlacLastFormat(int *rate, int *bits, int *channels);

#ifdef __cplusplus
}
#endif

#endif
