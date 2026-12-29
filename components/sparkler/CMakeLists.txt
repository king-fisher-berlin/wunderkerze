idf_component_register(SRCS "sparkler.c" "sparkler_render.c" "sparkler_sound.c"
    INCLUDE_DIRS "include" PRIV_INCLUDE_DIRS "priv" LDFRAGMENTS "linker.lf")
target_compile_options(${COMPONENT_LIB} PRIVATE -ffast-math)
