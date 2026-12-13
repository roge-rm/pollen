// SPDX-License-Identifier: GPL-3.0-or-later
// mbedTLS config for the host TLS test (test_tlspsk.c): mbedTLS's default
// config plus what Pollen changes in sdkconfig.defaults and mbedtls_user.h.
#include "mbedtls_user.h"
#undef MBEDTLS_SSL_TLS1_3_COMPATIBILITY_MODE
#undef MBEDTLS_SSL_TLS1_3_KEY_EXCHANGE_MODE_EPHEMERAL_ENABLED
#undef MBEDTLS_SSL_EARLY_DATA
