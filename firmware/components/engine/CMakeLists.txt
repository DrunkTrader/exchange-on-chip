# Compiles the repo's engine/ and protocol/ for the chip. There is no second copy of the source.
set(engine ../../../engine)
set(protocol ../../../protocol)
idf_component_register(SRCS ${engine}/src/exchange.cpp ${engine}/src/replay.cpp
                            ${protocol}/src/chip_session.cpp
                       INCLUDE_DIRS ${engine}/include ${protocol}/include
                       LDFRAGMENTS linker.lf)
# -O3 inlines the small functions that -O2 calls for every fill (D23).
set_source_files_properties(${engine}/src/exchange.cpp PROPERTIES COMPILE_OPTIONS -O3)
