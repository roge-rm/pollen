// SPDX-License-Identifier: GPL-3.0-or-later
// TLS offload request, replies and slots (firmware/s3/main/tlsreq.c).
#include <errno.h>
#include <string.h>
#include "check.h"
#include "tlsreq.h"

static tlsreq_result parse(const char *s, char *host, uint16_t *port, size_t *used, const char **why)
{
    return tlsreq_parse(s, strlen(s), host, port, used, why);
}

static void test_good(void)
{
    char host[TLSREQ_HOST_MAX + 1];
    uint16_t port = 0;
    size_t used = 0;
    const char *why;
    CHECK_EQ(parse("TLS1 imap.gmail.com 993\r\n", host, &port, &used, &why), TLSREQ_OK);
    CHECK(strcmp(host, "imap.gmail.com") == 0);
    CHECK_EQ(port, 993);
    CHECK_EQ(used, 25);

    CHECK_EQ(parse("TLS1 142.250.1.108 1\r\n", host, &port, &used, &why), TLSREQ_OK);
    CHECK(strcmp(host, "142.250.1.108") == 0);
    CHECK_EQ(port, 1);
    CHECK_EQ(parse("TLS1 h 65535\r\n", host, &port, &used, &why), TLSREQ_OK);
    CHECK_EQ(port, 65535);
    CHECK_EQ(parse("TLS1 h 00465\r\n", host, &port, &used, &why), TLSREQ_OK);
    CHECK_EQ(port, 465);

    // Bytes after the line are left for the server.
    CHECK_EQ(parse("TLS1 smtp.gmail.com 465\r\nEHLO", host, &port, &used, &why), TLSREQ_OK);
    CHECK_EQ(used, 25);
}

static void test_more(void)
{
    char host[TLSREQ_HOST_MAX + 1];
    uint16_t port;
    size_t used;
    const char *why;
    CHECK_EQ(parse("", host, &port, &used, &why), TLSREQ_MORE);
    CHECK_EQ(parse("TLS1 imap.gmail.com 99", host, &port, &used, &why), TLSREQ_MORE);
    CHECK_EQ(parse("TLS1 imap.gmail.com 993\r", host, &port, &used, &why), TLSREQ_MORE);

    // 299 bytes and no line end may still end at 300; 300 can't.
    char buf[400];
    memset(buf, 'a', sizeof(buf));
    CHECK_EQ(tlsreq_parse(buf, 299, host, &port, &used, &why), TLSREQ_MORE);
    CHECK_EQ(tlsreq_parse(buf, 300, host, &port, &used, &why), TLSREQ_BAD);
    CHECK(strcmp(why, "request too long") == 0);
}

static void test_length(void)
{
    char host[TLSREQ_HOST_MAX + 1];
    uint16_t port;
    size_t used;
    const char *why;
    // A line of exactly 300 bytes is fine if its host is; 301 isn't.
    char buf[320];
    strcpy(buf, "TLS1 ");
    size_t n = 5;
    // Labels of 60 and dots to a host of 253.
    const size_t hlen = 253;
    for (size_t i = 0; i < hlen; i++) {
        buf[n++] = (i % 61 == 60) ? '.' : 'a';
    }
    memcpy(buf + n, " 993\r\n", 7);
    n += 6;
    CHECK_EQ(n, 264);
    CHECK_EQ(tlsreq_parse(buf, n, host, &port, &used, &why), TLSREQ_OK);
    CHECK_EQ(strlen(host), 253);

    // Padded port to reach 300 and 301 bytes: 5 digits max, so use a
    // longer line with a bad host instead.
    char big[320];
    memset(big, 'a', sizeof(big));
    memcpy(big, "TLS1 ", 5);
    big[298] = '\r';
    big[299] = '\n';
    CHECK_EQ(tlsreq_parse(big, 300, host, &port, &used, &why), TLSREQ_BAD);
    CHECK(strcmp(why, "expected TLS1 host port") == 0);
    big[298] = 'a';
    big[299] = '\r';
    big[300] = '\n';
    CHECK_EQ(tlsreq_parse(big, 301, host, &port, &used, &why), TLSREQ_BAD);
    CHECK(strcmp(why, "request too long") == 0);

    // A host over 253 is refused.
    strcpy(buf, "TLS1 ");
    n = 5;
    for (size_t i = 0; i < 254; i++) {
        buf[n++] = (i % 61 == 60) ? '.' : 'a';
    }
    memcpy(buf + n, " 993\r\n", 7);
    n += 6;
    CHECK_EQ(tlsreq_parse(buf, n, host, &port, &used, &why), TLSREQ_BAD);
    CHECK(strcmp(why, "bad host") == 0);
}

static void test_bad(void)
{
    char host[TLSREQ_HOST_MAX + 1];
    uint16_t port;
    size_t used;
    const char *why;
    static const char *const bad[] = {
        "TLS1 imap.gmail.com 993\n",        // LF alone
        "tls1 imap.gmail.com 993\r\n",      // verb is case-sensitive
        "TLS2 imap.gmail.com 993\r\n",
        "TLS imap.gmail.com 993\r\n",
        "TLS1  imap.gmail.com 993\r\n",     // two spaces
        "TLS1 imap.gmail.com  993\r\n",
        "TLS1 imap.gmail.com 993 \r\n",
        " TLS1 imap.gmail.com 993\r\n",
        "TLS1 imap.gmail.com\r\n",
        "TLS1 imap.gmail.com 993 x\r\n",
        "TLS1\timap.gmail.com 993\r\n",
        "TLS1 imap.gmail.com 0\r\n",
        "TLS1 imap.gmail.com 65536\r\n",
        "TLS1 imap.gmail.com 100000\r\n",
        "TLS1 imap.gmail.com +993\r\n",
        "TLS1 imap.gmail.com -1\r\n",
        "TLS1 imap.gmail.com 99a\r\n",
        "TLS1 imap.gmail.com \r\n",
        "TLS1  993\r\n",
        "TLS1 imap..gmail.com 993\r\n",
        "TLS1 .gmail.com 993\r\n",
        "TLS1 gmail.com. 993\r\n",
        "TLS1 -gmail.com 993\r\n",
        "TLS1 gm@il.com 993\r\n",
        "TLS1 gmail.com:993 993\r\n",
        "TLS1 [::1] 993\r\n",
        "TLS1 caf\xc3\xa9.ca 993\r\n",
        "\r\n",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK_EQ(parse(bad[i], host, &port, &used, &why), TLSREQ_BAD);
        CHECK(why[0] != 0);
    }
    // A NUL in the host.
    const char nul[] = "TLS1 a\0b 993\r\n";
    CHECK_EQ(tlsreq_parse(nul, sizeof(nul) - 1, host, &port, &used, &why), TLSREQ_BAD);
}

static void test_host(void)
{
    CHECK(tlsreq_host_ok("a"));
    CHECK(tlsreq_host_ok("imap.gmail.com"));
    CHECK(tlsreq_host_ok("IMAP.GMAIL.COM"));
    CHECK(tlsreq_host_ok("_dmarc.x-y.ca"));
    CHECK(tlsreq_host_ok("10.0.0.1"));
    char label[70];
    memset(label, 'a', sizeof(label));
    label[63] = 0;
    CHECK(tlsreq_host_ok(label));
    label[63] = 'a';
    label[64] = 0;
    CHECK(!tlsreq_host_ok(label));
    CHECK(!tlsreq_host_ok(""));
    CHECK(!tlsreq_host_ok("a b"));
    CHECK(!tlsreq_host_ok("a/b"));
}

static void test_reply(void)
{
    char out[64];
    CHECK_EQ(tls_err_reply(out, sizeof(out), TLS_ERR_BUSY, "all sessions in use"),
             strlen("ERR BUSY all sessions in use\r\n"));
    CHECK(strcmp(out, "ERR BUSY all sessions in use\r\n") == 0);
    tls_err_reply(out, sizeof(out), TLS_ERR_OFF, "");
    CHECK(strcmp(out, "ERR OFF\r\n") == 0);
    tls_err_reply(out, sizeof(out), TLS_ERR_CERT, "bad\r\nOK\r\n");
    CHECK(strcmp(out, "ERR CERT bad??OK??\r\n") == 0);
    // Cut to fit, still ending in CR LF.
    char small[12];
    size_t n = tls_err_reply(small, sizeof(small), TLS_ERR_TIMEOUT, "no answer");
    CHECK_EQ(n, 11);
    CHECK(strcmp(small, "ERR TIMEO\r\n") == 0);

    static const char *const want[] = {"OFF", "BUSY", "BADREQ", "DNS", "CONNECT", "TIMEOUT",
                                       "CLOCK", "CERT", "TLS", "NOWIFI"};
    for (int i = 0; i < TLS_ERR_COUNT; i++) {
        CHECK(strcmp(tls_err_name((tls_err)i), want[i]) == 0);
        CHECK(tls_err_note((tls_err)i)[0] != 0);
    }
}

static void test_errors(void)
{
    CHECK_EQ(tls_err_for_connect(ECONNREFUSED), TLS_ERR_CONNECT);
    CHECK_EQ(tls_err_for_connect(ECONNRESET), TLS_ERR_CONNECT);
    CHECK_EQ(tls_err_for_connect(ENETUNREACH), TLS_ERR_NOWIFI);
    CHECK_EQ(tls_err_for_connect(EHOSTUNREACH), TLS_ERR_NOWIFI);
    CHECK_EQ(tls_err_for_connect(ETIMEDOUT), TLS_ERR_TIMEOUT);

    CHECK_EQ(tls_err_for_handshake(TLSREQ_MBEDTLS_CERT_VERIFY_FAILED, false), TLS_ERR_CERT);
    CHECK_EQ(tls_err_for_handshake(TLSREQ_MBEDTLS_CERT_VERIFY_FAILED, true), TLS_ERR_CERT);
    CHECK_EQ(tls_err_for_handshake(-0x7780, false), TLS_ERR_TLS);
    CHECK_EQ(tls_err_for_handshake(-0x6900, true), TLS_ERR_TIMEOUT);

    CHECK(strcmp(tls_cert_why(TLSREQ_BADCERT_CN_MISMATCH | TLSREQ_BADCERT_EXPIRED), "name doesn't match") == 0);
    CHECK(strcmp(tls_cert_why(TLSREQ_BADCERT_NOT_TRUSTED), "not trusted") == 0);
    CHECK(strcmp(tls_cert_why(TLSREQ_BADCERT_EXPIRED), "expired") == 0);
    CHECK(strcmp(tls_cert_why(TLSREQ_BADCERT_FUTURE), "not valid yet") == 0);
    CHECK(strcmp(tls_cert_why(0), "certificate check failed") == 0);
}

static void test_slots(void)
{
    uint8_t used = 0;
    CHECK_EQ(tls_slot_take(&used), 0);
    CHECK_EQ(tls_slot_take(&used), 1);
    CHECK_EQ(tls_slot_take(&used), 2);
    CHECK_EQ(tls_slot_count(used), 3);
    CHECK_EQ(tls_slot_take(&used), -1);
    tls_slot_give(&used, 1);
    CHECK_EQ(tls_slot_count(used), 2);
    CHECK_EQ(tls_slot_take(&used), 1);
    tls_slot_give(&used, -1);
    tls_slot_give(&used, 3);
    CHECK_EQ(tls_slot_count(used), 3);
    tls_slot_give(&used, 0);
    tls_slot_give(&used, 0);
    CHECK_EQ(tls_slot_count(used), 2);
}

static void test_ends(void)
{
    CHECK(!tls_end_resets_pda(TLS_END_PDA_CLOSED));
    CHECK(!tls_end_resets_pda(TLS_END_SERVER_CLOSED));
    CHECK(!tls_end_resets_pda(TLS_END_IDLE));
    CHECK(tls_end_resets_pda(TLS_END_SERVER_ERROR));
    CHECK(tls_end_resets_pda(TLS_END_PDA_ERROR));
    CHECK(tls_end_resets_pda(TLS_END_CALL));
    CHECK(tls_end_is_error(TLS_END_SERVER_ERROR));
    CHECK(!tls_end_is_error(TLS_END_PDA_CLOSED));
    CHECK(strcmp(tls_end_text(TLS_END_IDLE), "idle 30 min") == 0);
}

void test_tlsreq(void)
{
    test_good();
    test_more();
    test_length();
    test_bad();
    test_host();
    test_reply();
    test_errors();
    test_slots();
    test_ends();
}
