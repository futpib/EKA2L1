set(SOURCE_12L1R_PUBLIC
        include/cpu/12l1r/common.h
        include/cpu/12l1r/exclusive_monitor.h
        include/cpu/12l1r/tlb.h
        src/12l1r/common.cpp
        src/12l1r/exclusive_monitor.cpp)

set(SOURCE_12L1R
        include/cpu/12l1r/decoder/decoder_detail.h
        include/cpu/12l1r/decoder/matcher.h
        include/cpu/12l1r/encoding/arm.h
        include/cpu/12l1r/encoding/thumb16.h
        include/cpu/12l1r/encoding/thumb32.h
        include/cpu/12l1r/arm_12l1r.h
        include/cpu/12l1r/arm_visitor.h
        include/cpu/12l1r/block_cache.h
        include/cpu/12l1r/block_gen.h
        include/cpu/12l1r/core_state.h
        include/cpu/12l1r/float_marker.h
        include/cpu/12l1r/reg_cache.h
        include/cpu/12l1r/reg_loc.h
        include/cpu/12l1r/thumb_visitor.h
        include/cpu/12l1r/visit_session.h
        src/12l1r/tests/imb_range.cpp
        src/12l1r/tests/mem_stress.cpp
        src/12l1r/tests/reg_cache_stress.cpp
        src/12l1r/tests/test_cpu.cpp
        src/12l1r/tests/test_cpu.h
        src/12l1r/tests/test_entry.cpp
        src/12l1r/tests/vfp.cpp
        src/12l1r/translate/branch.cpp
        src/12l1r/translate/coprocessor.cpp
        src/12l1r/translate/data_processing.cpp
        src/12l1r/translate/extension.cpp
        src/12l1r/translate/hint.cpp
        src/12l1r/translate/interrupt.cpp
        src/12l1r/translate/load_store.cpp
        src/12l1r/translate/miscs.cpp
        src/12l1r/translate/multiply.cpp
        src/12l1r/translate/saturated.cpp
        src/12l1r/translate/status_register_access.cpp
        src/12l1r/translate/synchronization.cpp
        src/12l1r/translate/vfp.cpp
        src/12l1r/arm_12l1r.cpp
        src/12l1r/arm_visitor.cpp
        src/12l1r/block_cache.cpp
        src/12l1r/block_gen.cpp
        src/12l1r/core_state.cpp
        src/12l1r/float_marker.cpp
        src/12l1r/reg_cache.cpp
        src/12l1r/reg_loc.cpp
        src/12l1r/thumb_visitor.cpp
        src/12l1r/visit_session.cpp)

set(SOURCE_DYNCOM
        include/cpu/dyncom/vfp/asm_vfp.h
        include/cpu/dyncom/vfp/vfp_helper.h
        include/cpu/dyncom/vfp/vfp.h
        include/cpu/dyncom/vfp/vfpinstr.h
        include/cpu/dyncom/arm_dyncom.h
        include/cpu/dyncom/arm_dyncom_dec.h
        include/cpu/dyncom/arm_dyncom_interpreter.h
        include/cpu/dyncom/arm_dyncom_run.h
        include/cpu/dyncom/arm_dyncom_thumb.h
        include/cpu/dyncom/arm_dyncom_trans.h
        include/cpu/dyncom/arm_regformat.h
        include/cpu/dyncom/armstate.h
        include/cpu/dyncom/armsupp.h
        src/dyncom/vfp/vfp.cpp
        src/dyncom/vfp/vfpdouble.cpp
        src/dyncom/vfp/vfpsingle.cpp
        src/dyncom/arm_dyncom.cpp
        src/dyncom/armstate.cpp
        src/dyncom/armsupp.cpp)

# Browser production contains only the compiled CPU. The standalone WASM
# correctness target links the independent interpreter directly as its oracle.
if (NOT EMSCRIPTEN OR EKA2L1_COOPERATIVE_JS)
    list(APPEND SOURCE_DYNCOM
        src/dyncom/arm_dyncom_dec.cpp
        src/dyncom/arm_dyncom_interpreter.cpp
        src/dyncom/arm_dyncom_thumb.cpp
        src/dyncom/arm_dyncom_trans.cpp)
endif()

set(SOURCE_AOT
        src/aot/compiled_loop.cpp
        src/aot/memory_experiment.cpp
        src/aot/memory_access_profile.cpp
        include/cpu/aot/aot_registry.h
        include/cpu/aot/aot_runtime.h
        include/cpu/aot/byte_compare.h
    include/cpu/aot/code_cache.h
    include/cpu/aot/state_locals.h
        include/cpu/aot/state_liveness.h
        src/aot/state_liveness.cpp
        include/cpu/aot/wasm_cost.h
        include/cpu/aot/wasm_cost_model.def
        include/cpu/aot/arm_translator.h
        include/cpu/aot/thumb_translator.h
        include/cpu/aot/wasm_emitter.h
        src/aot/code_compare.cpp
        src/aot/aot_registry.cpp
        src/aot/aot_runtime.cpp
        src/aot/arm_translator.cpp
        src/aot/thumb_translator.cpp
        src/aot/wasm_emitter.cpp)

add_library(cpu
        include/cpu/arm_analyser.h
        include/cpu/arm_analyser_capstone.h
        include/cpu/arm_factory.h
        include/cpu/arm_interface.h
        include/cpu/arm_utils.h
        src/arm_analyser_capstone.cpp
        src/arm_analyser.cpp
        src/arm_factory.cpp
        src/arm_utils.cpp
        ${SOURCE_12L1R_PUBLIC}
        ${SOURCE_DYNCOM}
        ${SOURCE_AOT})

# Build the CPU module with the dyncom interpreter only (no dynarmic). Used by
# the dyncom differential test harness, which only needs the interpreter and
# otherwise would drag in dynarmic (which fails to build host-side against newer
# libc++ via boost's removed std::unary_function). Default OFF.
option(EKA2L1_CPU_DYNCOM_ONLY "Build the CPU module with the dyncom interpreter only (no dynarmic)" OFF)

# VFP's instruction-level trace sites sit directly on dyncom's hottest path: one
# log line per float loaded or stored, each synchronously flushed (spdlog
# flush_on = debug). Float-heavy guest code drowns in them. Compile them out
# unless a diagnostic build explicitly asks for them — including in Debug, whose
# default log filter is "*:trace" and would otherwise enable them by default.
option(EKA2L1_DYNCOM_VFP_TRACE "Keep dyncom VFP trace logging" OFF)
if (NOT EKA2L1_DYNCOM_VFP_TRACE)
    target_compile_definitions(cpu PRIVATE EKA2L1_DYNCOM_DISABLE_VFP_TRACE=1)
endif()

if (ARCHITECTURE_ARM32)
    target_sources(cpu PRIVATE ${SOURCE_12L1R})
    target_link_libraries(cpu PRIVATE Catch2)
elseif (EMSCRIPTEN OR (EKA2L1_IOS AND NOT EKA2L1_IOS_DYNARMIC) OR EKA2L1_CPU_DYNCOM_ONLY)
    # iOS builds without EKA2L1_IOS_DYNARMIC run the dyncom interpreter only.
    # This is the App Store / TestFlight configuration: no JIT code is
    # compiled in.
    message(STATUS "cpu: linking without dynarmic (dyncom only)")
    if (EKA2L1_CPU_DYNCOM_ONLY)
        # On a non-iOS host the dynarmic-detection macro would otherwise pull in
        # the dynarmic headers; force it off for the dyncom-only build.
        target_compile_definitions(cpu PRIVATE EKA2L1_CPU_DYNCOM_ONLY_BUILD=1)
    endif()
else()
    target_sources(cpu PRIVATE
            include/cpu/arm_dynarmic.h
            src/arm_dynarmic.cpp)
    target_link_libraries(cpu
            PRIVATE
            dynarmic)
endif()

if(EKA2L1_COOPERATIVE_JS AND EKA2L1_COUNTED_JS)
    target_compile_definitions(cpu PRIVATE EKA2L1_COUNTED_JS=1)
    if(EKA2L1_COUNTED_WASM)
        target_compile_definitions(cpu PRIVATE EKA2L1_COUNTED_WASM=1)
    endif()
    target_sources(cpu PRIVATE
        include/cpu/aot/counted_js.h
        src/aot/counted_js.cpp
        src/aot/counted_bridge.cpp)
endif()

if(EKA2L1_COOPERATIVE_JS AND EKA2L1_COUNTED_LOOP_JS)
    target_compile_definitions(cpu PRIVATE EKA2L1_COUNTED_LOOP_JS=1)
    target_sources(cpu PRIVATE
        include/cpu/aot/loop_js.h
        include/cpu/aot/loop_pattern.h
        src/aot/loop_js.cpp
        src/aot/loop_bridge.cpp)
endif()

if(EKA2L1_DIRECT_SEMANTICS)
    target_compile_definitions(cpu PUBLIC EKA2L1_DIRECT_SEMANTICS=1)
    target_link_libraries(cpu PRIVATE mbedcrypto)
    target_sources(cpu PRIVATE include/cpu/aot/semantic_window.h src/aot/semantic_audio.h
        src/aot/semantic_mesh.h src/aot/semantic_pixels.h src/aot/semantic_transform.h)
    set_source_files_properties(src/aot/semantic_bridge.cpp src/aot/semantic_js.cpp PROPERTIES COMPILE_OPTIONS -msimd128)
endif()
if(EKA2L1_COUNTED_LOOP_JS OR EKA2L1_DIRECT_SEMANTICS)
    target_sources(cpu PRIVATE
        include/cpu/aot/semantic_js.h
        src/aot/semantic_js.cpp
        src/aot/semantic_bridge.cpp)
endif()

if(EKA2L1_COOPERATIVE_JS AND EKA2L1_PACKED_PIXEL_JS)
    target_compile_definitions(cpu PRIVATE EKA2L1_PACKED_PIXEL_JS=1)
    target_sources(cpu PRIVATE include/cpu/aot/packed_pixel_pattern.h)
endif()

if(EKA2L1_COOPERATIVE_JS AND EKA2L1_COUNTED_REGION_JS)
    target_compile_definitions(cpu PRIVATE EKA2L1_COUNTED_REGION_JS=1)
    target_sources(cpu PRIVATE
        include/cpu/aot/region_js.h
        include/cpu/aot/region_pattern.h
        src/aot/region_js.cpp
        src/aot/region_bridge.cpp)
endif()

if(EKA2L1_COOPERATIVE_JS AND EKA2L1_WORD_INCREMENT_JS)
    target_compile_definitions(cpu PRIVATE EKA2L1_WORD_INCREMENT_JS=1)
    target_sources(cpu PRIVATE
        include/cpu/aot/word_increment.h
        src/aot/word_increment.cpp)
endif()

target_include_directories(cpu PUBLIC include)
target_include_directories(cpu PRIVATE ${capstone_INCLUDE_DIRS})

target_link_libraries(cpu PUBLIC common)
target_link_libraries(cpu PRIVATE xxHash)
target_link_libraries(cpu
        PRIVATE
        capstone)

# Differential test harness for the dyncom interpreter (self-A/B + golden ALU
# oracle over randomized instruction streams). Standalone host tool, default OFF;
# see scripts/cpu_difftest.sh.
option(EKA2L1_BUILD_DYNCOM_DIFFTEST "Build the dyncom interpreter differential test harness" OFF)
if (EKA2L1_BUILD_DYNCOM_DIFFTEST)
    # The test-only VFP selector lets one process compare host-fast and
    # reference-softfloat execution without changing production state.
    target_compile_definitions(cpu PUBLIC EKA2L1_DYNCOM_DIFFTEST=1)
    add_executable(dyncom_difftest src/dyncom/tests/dyncom_difftest.cpp)
    target_link_libraries(dyncom_difftest PRIVATE cpu common dynarmic)

endif()
if (EMSCRIPTEN AND NOT EKA2L1_COOPERATIVE_JS)
    set_source_files_properties(src/aot/code_compare.cpp PROPERTIES COMPILE_OPTIONS "-msimd128")
endif()


option(EKA2L1_AOT_SOURCE_MAPS "Emit guest provenance metadata for native profiling" OFF)
if(EKA2L1_AOT_SOURCE_MAPS)
    target_compile_definitions(cpu PUBLIC EKA2L1_AOT_SOURCE_MAPS=1)
endif()

option(EKA2L1_MEMORY_ACCESS_PROFILE "Count guest memory accesses and chunk lifetimes in diagnostic builds" OFF)
if(EKA2L1_MEMORY_ACCESS_PROFILE)
    target_compile_definitions(cpu PUBLIC EKA2L1_MEMORY_ACCESS_PROFILE=1)
endif()

if(EKA2L1_COOPERATIVE_JS AND EKA2L1_COUNTED_DIRECT_JS)
    target_compile_definitions(cpu PRIVATE EKA2L1_COUNTED_DIRECT_JS=1)
    target_sources(cpu PRIVATE
        include/cpu/aot/direct_js.h
        src/aot/direct_js.cpp
        src/aot/direct_bridge.cpp)
endif()
