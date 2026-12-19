cmake_minimum_required(VERSION 3.16)
project(snesrecomp C CXX)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Options
option(SNESRECOMP_BUILD_EXAMPLES "Build example programs" ON)
option(SNESRECOMP_MENU "Build the Dear ImGui menu overlay (File/Graphics/Sound/Controller/Help)" ON)

# SDL2
find_package(SDL2 REQUIRED)

# --- Dear ImGui (static lib) — only when the menu overlay is enabled ---
if(SNESRECOMP_MENU)
    set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
    add_library(imgui STATIC
        ${IMGUI_DIR}/imgui.cpp
        ${IMGUI_DIR}/imgui_draw.cpp
        ${IMGUI_DIR}/imgui_tables.cpp
        ${IMGUI_DIR}/imgui_widgets.cpp
        ${IMGUI_DIR}/backends/imgui_impl_sdl2.cpp
        ${IMGUI_DIR}/backends/imgui_impl_sdlrenderer2.cpp
    )
    target_include_directories(imgui PUBLIC ${IMGUI_DIR})
    target_link_libraries(imgui PUBLIC SDL2::SDL2)
    if(MSVC)
        target_compile_options(imgui PRIVATE /W0)
    else()
        target_compile_options(imgui PRIVATE -w)
    endif()
    set(SNESRECOMP_MENU_SRC src/menu_overlay.cpp)
else()
    set(SNESRECOMP_MENU_SRC src/menu_overlay_stub.c)
endif()

# --- the emulated 65816 ---
# ON (default): LakeSnes's processor is built, which the timed loop and the
# validation harness need -- they run the cartridge's own code beside ours.
# OFF: the game runs only as translated C; src/cpu_absent.c takes its place
# and a routine that was never translated stops the program instead of
# quietly falling back to emulation.
option(SNESRECOMP_EMULATED_CPU "Build the emulated 65816" ON)

# OFF: src/dma_native.c takes the place of LakeSnes's DMA. It keeps the
# hardware's registers but does a transfer in one go, without the cycle
# bookkeeping an emulated CPU needs -- see docs/CHIP_USE.md for the modes
# the game actually asks for.
option(SNESRECOMP_EMULATED_DMA "Build the emulated DMA" ON)

# OFF: src/input_native.c takes the place of LakeSnes's input.c. The code is
# the same; it moves our own controller work out of the vendored tree.
option(SNESRECOMP_EMULATED_INPUT "Build the controllers from the vendored tree" ON)

# OFF: src/ppu_native.c draws the picture instead of LakeSnes's ppu.c. The
# register file is the hardware's; the drawing is ours and covers modes 1
# and 2, sprites, one window, mosaic and simple colour math -- what the game
# asks for per docs/CHIP_USE.md.
option(SNESRECOMP_EMULATED_PPU "Build the emulated PPU" ON)

# OFF: src/dsp_native.c mixes the sound instead of LakeSnes's dsp.c. Same
# voices and the same hardware tables, without the echo stage the game
# never switches on.
option(SNESRECOMP_EMULATED_DSP "Build the emulated sound mixer" ON)

# OFF: src/machine_native.c is the machine the cartridge sits in -- the beam,
# the clock, the interrupts, the bus and the processor's own registers.
option(SNESRECOMP_EMULATED_MACHINE "Build the machine from the vendored tree" ON)

# OFF: src/state_native.c writes the machine's state out and reads it back.
# The bytes it lays down are the same either way -- a state has to survive a
# rebuild, because F5 and F8 keep one on disk.
option(SNESRECOMP_EMULATED_STATE "Build the state writer from the vendored tree" ON)

# OFF: src/apu_native.c is the sound chip's shell -- its clock, its three
# timers and the letterbox between the two processors. Not its processor:
# that is the driver being translated in src/spc_driver.c, and LakeSnes's
# spc.c still runs whatever of it is not translated yet.
option(SNESRECOMP_EMULATED_APU "Build the sound chip's shell from the vendored tree" ON)

# OFF: src/cart_native.c maps the cartridge and src/rom_native.c loads it.
# This game sits in a plain LoROM cartridge of 1 MiB with 32 KiB of
# battery-backed RAM, so that is all those two map, and the SuperFX and the
# DSP-1 that the vendored mapper mentions -- 2904 lines of coprocessor this
# cartridge does not have -- leave the program with them.
option(SNESRECOMP_EMULATED_CART "Build the mapper for every cartridge type" ON)

# --- LakeSnes hardware backend (static lib) ---
# Six of LakeSnes's files are kept in ext/lakesnes-local rather than taken
# from the submodule: they are the ones we changed, and this project's own
# code needs those changes -- g_spc_tick_count is defined and counted in
# apu.c and spc.c, and g_dma_atomic is honoured in dma.c. A commit in the
# submodule is no use for that: its remote belongs to somebody else, so a
# pointer to such a commit cannot be resolved by anyone who clones this.
# See ext/lakesnes-local/PROVENANCE.md.
# We compile all of LakeSnes's snes/ directory. The CPU and input modules
# are included for completeness (DMA/etc. reference them), but in a recomp
# project the CPU is replaced by native recompiled code.
set(LAKESNES_DIR ${CMAKE_CURRENT_SOURCE_DIR}/ext/LakeSnes/snes)

if(SNESRECOMP_EMULATED_CPU)
    set(LAKESNES_CPU_SRC ${LAKESNES_DIR}/cpu.c)
else()
    set(LAKESNES_CPU_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/cpu_absent.c)
endif()

if(SNESRECOMP_EMULATED_DMA)
    set(LAKESNES_DMA_SRC ${CMAKE_CURRENT_SOURCE_DIR}/ext/lakesnes-local/dma.c)
else()
    set(LAKESNES_DMA_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/dma_native.c)
endif()

if(SNESRECOMP_EMULATED_INPUT)
    set(LAKESNES_INPUT_SRC ${LAKESNES_DIR}/input.c)
else()
    set(LAKESNES_INPUT_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/input_native.c)
endif()

if(SNESRECOMP_EMULATED_PPU)
    set(LAKESNES_PPU_SRC ${CMAKE_CURRENT_SOURCE_DIR}/ext/lakesnes-local/ppu.c)
else()
    set(LAKESNES_PPU_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/ppu_native.c)
endif()

if(SNESRECOMP_EMULATED_DSP)
    set(LAKESNES_DSP_SRC ${CMAKE_CURRENT_SOURCE_DIR}/ext/lakesnes-local/dsp.c)
else()
    set(LAKESNES_DSP_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/dsp_native.c)
endif()

if(SNESRECOMP_EMULATED_MACHINE)
    set(LAKESNES_MACHINE_SRC ${CMAKE_CURRENT_SOURCE_DIR}/ext/lakesnes-local/snes.c)
else()
    set(LAKESNES_MACHINE_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/machine_native.c)
endif()

if(SNESRECOMP_EMULATED_STATE)
    set(LAKESNES_STATE_SRC ${LAKESNES_DIR}/statehandler.c)
else()
    set(LAKESNES_STATE_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/state_native.c)
endif()

if(SNESRECOMP_EMULATED_APU)
    set(LAKESNES_APU_SRC ${CMAKE_CURRENT_SOURCE_DIR}/ext/lakesnes-local/apu.c)
else()
    set(LAKESNES_APU_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/apu_native.c)
endif()

if(SNESRECOMP_EMULATED_CART)
    set(LAKESNES_CART_SRC ${LAKESNES_DIR}/cart.c ${LAKESNES_DIR}/snes_other.c
                          ${LAKESNES_DIR}/dsp1.c ${LAKESNES_DIR}/gsu.c)
else()
    set(LAKESNES_CART_SRC ${CMAKE_CURRENT_SOURCE_DIR}/src/cart_native.c
                          ${CMAKE_CURRENT_SOURCE_DIR}/src/rom_native.c)
endif()

add_library(lakesnes_hw STATIC
    ${LAKESNES_APU_SRC}
    ${LAKESNES_CART_SRC}
    ${LAKESNES_CPU_SRC}
    ${LAKESNES_DMA_SRC}
    ${LAKESNES_DSP_SRC}
    ${LAKESNES_INPUT_SRC}
    ${LAKESNES_PPU_SRC}
    ${LAKESNES_MACHINE_SRC}
    ${CMAKE_CURRENT_SOURCE_DIR}/ext/lakesnes-local/spc.c
    ${LAKESNES_STATE_SRC}
)
target_include_directories(lakesnes_hw PUBLIC ${LAKESNES_DIR})
# Suppress warnings in third-party code
if(MSVC)
    target_compile_options(lakesnes_hw PRIVATE /W0)
else()
    target_compile_options(lakesnes_hw PRIVATE -w)
endif()

# --- snesrecomp adapter library (static lib) ---
add_library(snesrecomp STATIC
    src/snesrecomp.c
    src/spc_func_table.c
    src/spc_driver.c
    src/cpu.c
    src/bus.c
    src/romlog.c
    src/pack.c
    src/func_table.c
    src/recomp_interp.c
    src/platform_sdl.c
    src/input.c
    src/stb_impl.c
    ${SNESRECOMP_MENU_SRC}
)

if(NOT SNESRECOMP_EMULATED_CPU)
    # Travels to whatever links the library, so the launcher knows that the
    # translated path is the only one it can take.
    target_compile_definitions(snesrecomp PUBLIC SNESRECOMP_NO_EMULATED_CPU=1)
endif()
target_include_directories(snesrecomp
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${LAKESNES_DIR}
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/ext
)
find_package(sdl2-ttf CONFIG QUIET)
if(NOT sdl2-ttf_FOUND)
    find_package(SDL2_ttf QUIET)
endif()

target_link_libraries(snesrecomp
    PUBLIC  lakesnes_hw
    PUBLIC  SDL2::SDL2
)
if(SNESRECOMP_MENU)
    target_include_directories(snesrecomp PRIVATE ${IMGUI_DIR})
    target_link_libraries(snesrecomp PRIVATE imgui)
endif()
if(TARGET SDL2_ttf::SDL2_ttf)
    target_link_libraries(snesrecomp PUBLIC SDL2_ttf::SDL2_ttf)
    target_compile_definitions(snesrecomp PRIVATE SNESRECOMP_HAS_TTF=1)
elseif(TARGET SDL2::SDL2_ttf)
    target_link_libraries(snesrecomp PUBLIC SDL2::SDL2_ttf)
    target_compile_definitions(snesrecomp PRIVATE SNESRECOMP_HAS_TTF=1)
endif()

# --- Example: minimal recomp ---
if(SNESRECOMP_BUILD_EXAMPLES)
    add_executable(snesrecomp_minimal examples/minimal/main.c)
    target_link_libraries(snesrecomp_minimal PRIVATE snesrecomp SDL2::SDL2main)
endif()
