# pngle and miniz, unchanged (see README.md). Built without gamma
# correction, which would need floating point and a table per picture.
idf_component_register(SRCS "pngle.c" "miniz.c" INCLUDE_DIRS ".")
target_compile_definitions(${COMPONENT_LIB} PRIVATE PNGLE_NO_GAMMA_CORRECTION)
target_compile_options(${COMPONENT_LIB} PRIVATE -w)
