# ESP-IDF component: the plain C IrDA stack. Host tests live in test/.
idf_component_register(SRCS "sir.c" "irlap.c" INCLUDE_DIRS ".")
