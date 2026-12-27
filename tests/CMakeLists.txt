cmake_minimum_required(VERSION 3.23)

# add_executable(tests test.cpp)
# target_link_libraries(tests PRIVATE Catch2::Catch2WithMain)

add_compile_options(-fsanitize=address -fsanitize=undefined  -fno-omit-frame-pointer -fno-sanitize-recover)
add_link_options(-fsanitize=address -fsanitize=undefined -fno-omit-frame-pointer -fno-sanitize-recover -static-libasan -static-libubsan)


add_subdirectory(../src/qth ${CMAKE_BINARY_DIR}/src/qth)
add_executable(test_qth test_qth.cpp)
target_link_libraries(test_qth PRIVATE QTH Catch2::Catch2WithMain)
add_test(NAME test_qth COMMAND $<TARGET_FILE:test_qth> --colour-mode=ansi )

# test_itu_region: the ITU region of a position or a locator
# (src/itu_region.c, plain C, the locator maths from QTH)
add_executable(test_itu_region test_itu_region.cpp ${PROJECT_SOURCE_DIR}/src/itu_region.c)
target_include_directories(test_itu_region PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_itu_region PRIVATE QTH m Catch2::Catch2WithMain)
add_test(NAME test_itu_region COMMAND $<TARGET_FILE:test_itu_region> --colour-mode=ansi)

add_subdirectory(../src/ft8 ${CMAKE_BINARY_DIR}/src/ft8)
add_executable(test_ft8_qso test_ft8_qso.cpp)
target_link_libraries(test_ft8_qso PRIVATE ft8_core QTH aether_x6100_control Catch2::Catch2WithMain)
add_test(NAME test_ft8_qso COMMAND $<TARGET_FILE:test_ft8_qso> --colour-mode=ansi )


add_subdirectory(../third-party/js8core ${CMAKE_BINARY_DIR}/third-party/js8core)
add_subdirectory(../src/js8 ${CMAKE_BINARY_DIR}/src/js8)
add_executable(test_js8 test_js8.cpp)
target_include_directories(test_js8 PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_js8 PRIVATE JS8 JS8TestSignal js8core Catch2::Catch2WithMain)
target_compile_definitions(test_js8 PRIVATE CTY_DAT_PATH="${PROJECT_SOURCE_DIR}/third-party/cty/cty.dat"
                                           MAP_BIN_PATH="${PROJECT_SOURCE_DIR}/tools/map_data/js8_map.bin")
add_test(NAME test_js8 COMMAND $<TARGET_FILE:test_js8> --colour-mode=ansi )
# test_js8_db: params.db for every kind of card (src/cfg/js8_db.c with
# migrations.c; plain C, sqlite3 only). Its own binary: it stands in for
# db.cpp's cfg_db_get(), which test_cfg links.
add_executable(test_js8_db test_js8_db.cpp
    ${PROJECT_SOURCE_DIR}/src/cfg/js8_db.c ${PROJECT_SOURCE_DIR}/src/cfg/migrations.c)
target_include_directories(test_js8_db PRIVATE ${PROJECT_SOURCE_DIR}/src/cfg)
target_link_libraries(test_js8_db PRIVATE Catch2::Catch2WithMain sqlite3)
add_test(NAME test_js8_db COMMAND $<TARGET_FILE:test_js8_db> --colour-mode=ansi)

add_subdirectory(cfg)

add_subdirectory(../src/cw_decoder ${CMAKE_BINARY_DIR}/src/cw_decoder)
add_subdirectory(cw_decoder)

add_subdirectory(../src/cat ${CMAKE_BINARY_DIR}/src/cat)
add_executable(test_civ test_civ.cpp)
target_include_directories(test_civ PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_civ PRIVATE cat_core Catch2::Catch2WithMain)
add_test(NAME test_civ COMMAND $<TARGET_FILE:test_civ> --colour-mode=ansi)

# test_cat_lan: the network CAT (src/cat/lan, wfview's protocol) and who may
# use it: the real server on UDP 50001-50003, clients on 127.0.0.1 and
# 127.0.0.2
add_executable(test_cat_lan test_cat_lan.cpp)
target_include_directories(test_cat_lan PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_cat_lan PRIVATE cat_lan Catch2::Catch2WithMain)
add_test(NAME test_cat_lan COMMAND $<TARGET_FILE:test_cat_lan> --colour-mode=ansi)

# test_adif_rec: the ADIF records of the logs and of UDP (src/adif_rec.c,
# plain C)
add_executable(test_adif_rec test_adif_rec.cpp ${PROJECT_SOURCE_DIR}/src/adif_rec.c)
target_include_directories(test_adif_rec PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_adif_rec PRIVATE Catch2::Catch2WithMain)
add_test(NAME test_adif_rec COMMAND $<TARGET_FILE:test_adif_rec> --colour-mode=ansi)

# test_tx_level: the digital modes' drive level (src/tx_level.c, plain C,
# no radio) against a model radio.
add_executable(test_tx_level test_tx_level.cpp ${PROJECT_SOURCE_DIR}/src/tx_level.c)
target_include_directories(test_tx_level PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_tx_level PRIVATE Catch2::Catch2WithMain)
add_test(NAME test_tx_level COMMAND $<TARGET_FILE:test_tx_level> --colour-mode=ansi)

# test_digi_txq: the text queue of the PSK31, Olivia and RTTY transmitters
# (src/digi_txq.c, plain C and pthreads): typing while sending.
add_executable(test_digi_txq test_digi_txq.cpp ${PROJECT_SOURCE_DIR}/src/digi_txq.c)
target_include_directories(test_digi_txq PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_digi_txq PRIVATE Catch2::Catch2WithMain pthread)
add_test(NAME test_digi_txq COMMAND $<TARGET_FILE:test_digi_txq> --colour-mode=ansi)

# test_olivia: the Olivia modulator into the receiver, every variant of
# the Mode button (src/olivia*.c, plain C, no radio)
add_executable(test_olivia test_olivia.cpp
    ${PROJECT_SOURCE_DIR}/src/olivia.c ${PROJECT_SOURCE_DIR}/src/olivia_mod.c
    ${PROJECT_SOURCE_DIR}/src/olivia_demod.c ${PROJECT_SOURCE_DIR}/src/olivia_rx.c)
target_include_directories(test_olivia PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_olivia PRIVATE m Catch2::Catch2WithMain)
add_test(NAME test_olivia COMMAND $<TARGET_FILE:test_olivia> --colour-mode=ansi)

# test_fst4w: the FST4W receiver (src/fst4w_*.c) against WSJT-X's
# encoder, and signals through the WSPR worker's baseband
add_executable(test_fst4w test_fst4w.cpp
    ${PROJECT_SOURCE_DIR}/src/fst4w_decode.c ${PROJECT_SOURCE_DIR}/src/fst4w_ldpc.c
    ${PROJECT_SOURCE_DIR}/src/wspr_demod.c ${PROJECT_SOURCE_DIR}/src/wspr_encode.c
    ${PROJECT_SOURCE_DIR}/src/wspr_fano.c ${PROJECT_SOURCE_DIR}/src/wsprd/wsprd_utils.c
    ${PROJECT_SOURCE_DIR}/src/wsprd/nhash.c)
target_include_directories(test_fst4w PRIVATE ${PROJECT_SOURCE_DIR}/src ${PROJECT_SOURCE_DIR}/src/wsprd)
target_link_libraries(test_fst4w PRIVATE liquid m Catch2::Catch2WithMain)
add_test(NAME test_fst4w COMMAND $<TARGET_FILE:test_fst4w> --colour-mode=ansi)

# test_wspr_worker: the WSPR worker's slots with a late FST4W decode; its
# clock is the test's, 25 times as fast
add_library(wspr_worker_fast STATIC ${PROJECT_SOURCE_DIR}/src/wspr_worker.c)
target_include_directories(wspr_worker_fast PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_options(wspr_worker_fast PRIVATE "SHELL:-include ${CMAKE_CURRENT_SOURCE_DIR}/fast_clock.h")
add_executable(test_wspr_worker test_wspr_worker.cpp)
target_include_directories(test_wspr_worker PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(test_wspr_worker PRIVATE wspr_worker_fast m Catch2::Catch2WithMain)
add_test(NAME test_wspr_worker COMMAND $<TARGET_FILE:test_wspr_worker> --colour-mode=ansi)

# test_navtex_bulletin: the NavTex bulletin assembler on texts
# (src/navtex/bulletin.c, plain C)
add_executable(test_navtex_bulletin navtex/bulletin_test.c ${PROJECT_SOURCE_DIR}/src/navtex/bulletin.c)
target_include_directories(test_navtex_bulletin PRIVATE ${PROJECT_SOURCE_DIR}/src/navtex)
add_test(NAME test_navtex_bulletin COMMAND $<TARGET_FILE:test_navtex_bulletin>)

# test_dsc: the DSC decoder on synthetic calls at several SNR and fadings
# (tests/dsc/run_tests.py --check, with dsc_gen and dsc_wav built here):
# no call decoded WRONG, every call of the clean case verified
find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_executable(test_dsc_wav dsc/dsc_wav.c ${PROJECT_SOURCE_DIR}/src/dsc/dsc_decoder.c
    ${PROJECT_SOURCE_DIR}/src/dsc/dsc_format.c ${PROJECT_SOURCE_DIR}/src/dsc/dsc_mid.c)
target_include_directories(test_dsc_wav PRIVATE ${PROJECT_SOURCE_DIR}/src/dsc)
target_link_libraries(test_dsc_wav PRIVATE m)
add_executable(test_dsc_gen dsc/dsc_gen.c)
target_link_libraries(test_dsc_gen PRIVATE m)
set_target_properties(test_dsc_wav PROPERTIES OUTPUT_NAME dsc_wav RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/dsc)
set_target_properties(test_dsc_gen PROPERTIES OUTPUT_NAME dsc_gen RUNTIME_OUTPUT_DIRECTORY ${CMAKE_CURRENT_BINARY_DIR}/dsc)
add_test(NAME test_dsc COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/dsc/run_tests.py
    --bin ${CMAKE_CURRENT_BINARY_DIR}/dsc --check)

# test_ftx_freqs: the FT8 window's list of every FT8 and FT4 frequency
add_executable(test_ftx_freqs test_ftx_freqs.cpp ${PROJECT_SOURCE_DIR}/src/ftx_freqs.c)
target_include_directories(test_ftx_freqs PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_compile_definitions(test_ftx_freqs PRIVATE X6100_SOURCE_DIR="${PROJECT_SOURCE_DIR}")
target_link_libraries(test_ftx_freqs PRIVATE ft8_core Catch2::Catch2WithMain)
add_test(NAME test_ftx_freqs COMMAND $<TARGET_FILE:test_ftx_freqs> --colour-mode=ansi)
