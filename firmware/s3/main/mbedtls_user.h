// SPDX-License-Identifier: GPL-3.0-or-later
// Added to ESP-IDF's mbedTLS config (MBEDTLS_USER_CONFIG_FILE, see
// CMakeLists.txt). Also used by the host TLS test.
#ifndef MBEDTLS_USER_H
#define MBEDTLS_USER_H

// RFC 8449 record_size_limit for the secure IR link, which pMail may offer.
// Pollen caps its records at 2000 bytes either way.
#define MBEDTLS_SSL_RECORD_SIZE_LIMIT

// How far a ticket's age from the PDA may be off ours, in ms. It only
// guards against replayed early data, which Pollen doesn't take, and the
// Dana's clock drifts and gets set by hand.
#undef MBEDTLS_SSL_TLS1_3_TICKET_AGE_TOLERANCE
#define MBEDTLS_SSL_TLS1_3_TICKET_AGE_TOLERANCE 600000

#endif
