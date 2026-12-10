# ESP-IDF component: the plain C IrDA stack. Host tests live in test/.
idf_component_register(SRCS "sir.c" "irlap.c" "irlmp.c" "ias.c" "tinytp.c" "obex.c" "obex_client.c" "beam.c" "ircomm.c" "modem.c" "dialup.c" INCLUDE_DIRS ".")
