/* CONTRACT v1 - owner: P00b, implemented by P06 (on top of third_party/qrcodegen, MIT). Destination: src/base/qr.h.
 * Pure QR encoder (byte mode, ECC LOW like the Android app's ZXing call). Drawing: w_qr() in widgets.h. */
#ifndef SHRUG_QR_H
#define SHRUG_QR_H

enum { QR_ECC_LOW, QR_ECC_MEDIUM, QR_ECC_QUARTILE, QR_ECC_HIGH };

/* Fills modules (row-major, 1 = dark) and *size (modules per side, 21..177). cap = bytes available in modules
 * (177*177 always suffices). Returns 0 on success, -1 when the text does not fit. */
int qr_encode(const char *text, int ecc, unsigned char *modules, int cap, int *size);

#endif
