// SPDX-License-Identifier: GPL-3.0-or-later
// Small check macros for the host tests.
#ifndef CHECK_H
#define CHECK_H
#include <stdio.h>

extern int check_failures;
extern int check_count;

#define CHECK(cond) do { \
    check_count++; \
    if (!(cond)) { \
        check_failures++; \
        fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
    } \
} while (0)

#define CHECK_EQ(a, b) do { \
    long long va_ = (long long)(a), vb_ = (long long)(b); \
    check_count++; \
    if (va_ != vb_) { \
        check_failures++; \
        fprintf(stderr, "%s:%d: CHECK_EQ failed: %s = %lld, %s = %lld\n", \
                __FILE__, __LINE__, #a, va_, #b, vb_); \
    } \
} while (0)

void test_sir(void);
void test_capture(void);
void test_link(void);
void test_lmp(void);
void test_obex(void);
void test_fatname(void);
void test_obex_client(void);
void test_beam(void);
void test_owner(void);
void test_modem(void);
void test_dialup(void);
void test_bytering(void);
void test_cmdargs(void);
void test_uimodel(void);
void test_phonebook(void);
void test_telnet(void);
void test_webform(void);
void test_gfx(void);
void test_qr(void);
void test_tzlist(void);
void test_led(void);
void test_saver(void);
void test_usbfiles(void);
void test_tlsreq(void);
void test_pairlist(void);
void test_irhost(void);
void test_sync(void);
void test_rawlink(void);
void test_irkey(void);
void test_charset(void);
void test_urlx(void);
void test_httpx(void);
void test_htmlfilter(void);
void test_pagesplit(void);
void test_jsonx(void);
void test_wikipage(void);
void test_wikitext(void);
void test_wikidoc(void);
void test_gunzip(void);
void test_picture(void);

#endif
