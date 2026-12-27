// SPDX-License-Identifier: GPL-3.0-or-later
// Runs the IrDA host tests.
#include "check.h"

int check_failures;
int check_count;

int main(void)
{
    test_sir();
    test_capture();
    test_link();
    test_lmp();
    test_obex();
    test_fatname();
    test_obex_client();
    test_beam();
    test_owner();
    test_modem();
    test_dialup();
    test_bytering();
    test_cmdargs();
    test_uimodel();
    test_phonebook();
    test_telnet();
    test_webform();
    test_gfx();
    test_qr();
    test_tzlist();
    test_led();
    test_saver();
    test_usbfiles();
    test_tlsreq();
    test_charset();
    test_urlx();
    test_httpx();
    test_htmlfilter();
    test_pagesplit();
    test_jsonx();
    test_wikipage();
    test_wikitext();
    test_wikidoc();
    test_gunzip();
    test_picture();
    test_pairlist();
    test_irhost();
    test_sync();
    test_rawlink();
    test_irkey();
    printf("%d checks, %d failed\n", check_count, check_failures);
    return check_failures ? 1 : 0;
}
