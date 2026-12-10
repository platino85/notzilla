/* trust_anchors.h - built-in root CA list (see trust_anchors.c) */
#ifndef SB_TRUST_ANCHORS_H
#define SB_TRUST_ANCHORS_H
#include <stddef.h>
#include "../vendor/bearssl/inc/bearssl.h"
const br_x509_trust_anchor *sb_trust_anchors(size_t *num);
#endif
