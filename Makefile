CC ?= clang
CFLAGS := -std=c23 -O2 -Wall -Wextra -Werror
ifeq ($(shell uname -s),Darwin)
CS_LDFLAGS := -framework CoreFoundation -framework Security -framework CoreGraphics -framework ImageIO -framework AppKit -lcompression -lobjc
endif

.PHONY: all rapid clean symmaps one_test sdk-image dist dist-check FORCE

BUILD_SRCS := tools/rapidc_build.c tools/macro_build.c tools/pkg_graph.c tools/build_cache.c tools/dsym_emit.c \
	tools/app_bundle.c tools/asset_compile.c tools/car_compile.c tools/fs_gen.c linker/codesign.c compiler/debug_info.c \
	compiler/arena.c compiler/lexer.c compiler/text_literal.c compiler/text_cluster.c compiler/number_literal.c compiler/ast.c compiler/parser.c

RAPIDC_NAMED := compiler/arena.c compiler/out_file.c compiler/crash.c compiler/lexer.c compiler/text_literal.c compiler/text_cluster.c compiler/number_literal.c compiler/ast.c compiler/parser.c \
	sdk/rapidmod.c sdk/sdk_swift.c sdk/sdk_swift_v2.c sdk/sdk_catalog.c \
	compiler/macro_expand.c compiler/clang_import.c compiler/typecheck.c compiler/typecheck_convert.c compiler/typecheck_sdk.c compiler/typecheck_builtin.c compiler/typecheck_rmod.c \
	compiler/typecheck_types.c compiler/typecheck_names.c compiler/typecheck_metatype.c compiler/regex_names.c compiler/regex_text.c compiler/typecheck_regex.c compiler/typecheck_member.c compiler/typecheck_call.c compiler/typecheck_closure.c compiler/typecheck_builder.c compiler/typecheck_lvalue.c \
	compiler/typecheck_expr.c compiler/typecheck_operator.c compiler/typecheck_keypath.c compiler/typecheck_pattern.c compiler/typecheck_stmt.c \
	compiler/typecheck_decl.c compiler/typecheck_layout.c compiler/typecheck_effects.c compiler/typecheck_isolation.c compiler/typecheck_sendable.c compiler/typecheck_flow.c compiler/typecheck_rules.c compiler/typecheck_walk.c compiler/typecheck_ref.c compiler/typecheck_callee.c compiler/typecheck_library.c compiler/typecheck_index.c compiler/typecheck_model.c compiler/typecheck_wrapper.c compiler/typecheck_accessor.c compiler/typecheck_pointer.c compiler/typecheck_trial.c compiler/typecheck_generic.c compiler/typecheck_facts.c compiler/typecheck_module.c compiler/typecheck_rank.c compiler/typecheck_favor.c compiler/typecheck_join.c compiler/typecheck_available.c compiler/typecheck_opaque.c compiler/typecheck_opening.c compiler/spi_words.c compiler/avail_words.c \
	compiler/swift_header_emit.c compiler/swift_interface_emit.c tools/symbol_graph.c tools/build_cache.c \
	compiler/debug_info.c compiler/diagnostics.c \
	compiler/codegen_abi.c \
	compiler/rt_std.c compiler/rt_source.c compiler/rt_mangle.c compiler/rt_layout.c compiler/rt_nominal.c compiler/rt_generic.c compiler/rt_witness.c \
	compiler/driver_args.c compiler/driver_ask.c compiler/driver_options.c compiler/output_map.c sdk/json_cursor.c compiler/instrument_options.c \
	compiler/driver.c

SDK_BASE_SRCS := compiler/arena.c compiler/lexer.c compiler/text_literal.c compiler/text_cluster.c compiler/number_literal.c compiler/ast.c compiler/parser.c sdk/sdk_build.c sdk/sdk_demangle.c

SDK_IMAGE_BUILD_SRCS := tools/sdk_image_build.c $(SDK_BASE_SRCS) sdk/build_modules.c sdk/build_swift.c sdk/build_clang.c \
	sdk/build_bodies.c sdk/build_generics.c sdk/build_names.c sdk/build_resolve.c sdk/build_conform.c \
	sdk/build_signature.c sdk/build_inherit.c sdk/build_symbols.c sdk/build_exports.c sdk/sdk_image.c \
	sdk/sdk_image_ast.c sdk/sdk_image_write.c

SDK_EXTRACT_SRCS := tools/sdk_extract.c $(SDK_BASE_SRCS) sdk/extract_symbols.c sdk/extract_swift.c sdk/extract_clang.c \
	sdk/extract_facts.c sdk/extract_opaque.c sdk/extract_platform.c sdk/sdk_json.c sdk/modulemap.c sdk/tbd.c sdk/json_cursor.c

# Everything that follows a pattern is found by itself; nobody has to add a file to a list. The files above keep their
# places, so that the linked program does not change by the way it is built.
RAPIDC_FOUND := $(sort $(wildcard $(addsuffix *.c,$(addprefix compiler/,conf desugar pattern async_ rt_ typecheck) sdk/sdk_image one/)))
RAPIDC_SRCS := $(RAPIDC_NAMED) $(filter-out $(RAPIDC_NAMED) sdk/sdk_image_write.c,$(RAPIDC_FOUND))

# One object per file: `make -j8` builds them side by side. Linking wants -O2 too, or equal functions are not merged. SAN=1 uses
# the sanitizers for memory and undefined behaviour, TSAN=1 that for threads, each with a folder of its own.
ifdef SAN
OUT := build/san
SANFLAGS := -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=undefined
else ifdef TSAN
OUT := build/tsan
SANFLAGS := -O1 -g -fsanitize=thread
else
OUT := build/obj
endif
objects = $(patsubst %.c,$(OUT)/%.o,$(1))
$(OUT)/one/%.o $(OUT)/tests/%.o: STRICT := -Wpedantic -Wmissing-prototypes

$(OUT)/%.o: %.c Makefile
	@mkdir -p $(@D)
	@echo "cc $<"
	@$(CC) $(CFLAGS) $(STRICT) $(SANFLAGS) -Icompiler -Isdk -Ione -Itests/one/P01 -MMD -MP -c -o $@ $<

RAPID_BUILD_ONLY_SRCS := tools/rapidc_build.c tools/macro_build.c tools/pkg_graph.c tools/dsym_emit.c \
	tools/app_bundle.c tools/asset_compile.c tools/car_compile.c tools/fs_gen.c linker/codesign.c

RAPID_LD_ONLY_SRCS := linker/ld_options.c linker/ld_inputs.c linker/tbd_parse.c \
	linker/macho_archive.c linker/macho_tools.c

RAPID_SDK_ONLY_SRCS := sdk/sdk_build.c sdk/sdk_demangle.c sdk/extract_symbols.c sdk/extract_swift.c \
	sdk/extract_clang.c sdk/extract_facts.c sdk/extract_opaque.c sdk/extract_platform.c \
	sdk/sdk_json.c sdk/modulemap.c sdk/build_modules.c sdk/build_swift.c sdk/build_clang.c \
	sdk/build_bodies.c sdk/build_generics.c sdk/build_names.c sdk/build_resolve.c \
	sdk/build_conform.c sdk/build_signature.c sdk/build_inherit.c sdk/build_symbols.c \
	sdk/build_exports.c sdk/sdk_image_write.c

RAPID_RENAMED_OBJS := $(OUT)/rapid_parts/driver.o $(OUT)/rapid_parts/rapid_ld.o \
	$(OUT)/rapid_parts/sdk_extract.o $(OUT)/rapid_parts/sdk_image_build.o \
	$(OUT)/rapid_parts/sdk_tbd.o

RAPID_OBJS := $(call objects,$(filter-out compiler/driver.c,$(RAPIDC_SRCS)) \
	$(RAPID_BUILD_ONLY_SRCS) $(RAPID_LD_ONLY_SRCS) $(RAPID_SDK_ONLY_SRCS) tools/rapid_cli.c) \
	$(RAPID_RENAMED_OBJS)

$(OUT)/rapid_parts/driver.o: compiler/driver.c Makefile
	@mkdir -p $(@D)
	@echo "cc $< (rapid)"
	@$(CC) $(CFLAGS) $(SANFLAGS) -Dmain=rapid_driver_main -Icompiler -Isdk -Ione -Itests/one/P01 -MMD -MP -c -o $@ $<

$(OUT)/rapid_parts/rapid_ld.o: linker/rapid_ld.c linker/ld_options.def linker/ld_options.h Makefile
	@mkdir -p $(@D)
	@echo "cc $< (rapid)"
	@$(CC) $(CFLAGS) $(SANFLAGS) -Dmain=rapid_ld_main -Ilinker -MMD -MP -c -o $@ $<

$(OUT)/rapid_parts/sdk_extract.o: tools/sdk_extract.c Makefile
	@mkdir -p $(@D)
	@echo "cc $< (rapid)"
	@$(CC) $(CFLAGS) $(SANFLAGS) -Wframe-larger-than=65536 -Dmain=rapid_sdk_extract_main -Icompiler -Isdk -MMD -MP -c -o $@ $<

$(OUT)/rapid_parts/sdk_image_build.o: tools/sdk_image_build.c Makefile
	@mkdir -p $(@D)
	@echo "cc $< (rapid)"
	@$(CC) $(CFLAGS) $(SANFLAGS) -Wframe-larger-than=65536 -Dmain=rapid_sdk_image_build_main -Icompiler -Isdk -MMD -MP -c -o $@ $<

$(OUT)/rapid_parts/sdk_tbd.o: sdk/tbd.c Makefile
	@mkdir -p $(@D)
	@echo "cc $< (rapid)"
	@$(CC) $(CFLAGS) $(SANFLAGS) -Wframe-larger-than=65536 -Dtbd_parse=sdk_tbd_parse -Icompiler -Isdk -MMD -MP -c -o $@ $<

$(OUT)/tools/rapidc_build.o $(OUT)/tools/pkg_graph.o $(OUT)/tools/dsym_emit.o $(OUT)/tools/app_bundle.o $(OUT)/tools/asset_compile.o $(OUT)/tools/car_compile.o $(OUT)/tools/fs_gen.o: STRICT := -Wframe-larger-than=65536 -Itools -Ilinker
$(OUT)/tools/rapid_cli.o: STRICT := -Itools -Isdk
$(OUT)/linker/%.o: STRICT := -Ilinker
$(OUT)/sdk/%.o: STRICT := -Wframe-larger-than=65536

all: rapid linker/rapid-ld compiler/parse_audit sdk/test_sdk_rapidmod compiler/rapidc_v6 tools/rapidc-build tools/sdk_extract tools/sdk_image_build tools/sdk_image_compare tools/verify_sdk_abi tools/swift_comb_test

linker/rapid-ld: linker/rapid_ld.c linker/ld_options.c linker/ld_inputs.c linker/codesign.c linker/tbd_parse.c linker/macho_archive.c linker/macho_tools.c \
	linker/ld_options.def linker/ld_options.h build/flavor
	$(CC) $(CFLAGS) $(SANFLAGS) -pthread -o $@ $(filter %.c,$^) $(CS_LDFLAGS)

compiler/parse_audit: compiler/arena.c compiler/lexer.c compiler/text_literal.c compiler/text_cluster.c compiler/number_literal.c compiler/ast.c compiler/parser.c compiler/parse_audit.c
	$(CC) $(CFLAGS) -Wpedantic -o $@ $^

sdk/test_sdk_rapidmod: sdk/sdk_swift.c sdk/rapidmod.c sdk/test_sdk_rapidmod.c
	$(CC) $(CFLAGS) -o $@ $^

# The compiler has one place for both ways to build it, so it is linked again when the way changes.
build/flavor: FORCE
	@mkdir -p $(@D); [ "$$(cat $@ 2>/dev/null)" = "$(OUT)" ] || echo "$(OUT)" > $@
FORCE:

rapid: $(RAPID_OBJS) build/flavor
	@echo "ld $@"
	@$(CC) $(CFLAGS) $(SANFLAGS) $(LDFLAGS) -pthread -o $@ $(filter %.o,$^) -lz $(CS_LDFLAGS)

# Compatibility transition alias for scripts invoking compiler/rapidc_v6 (remove at final repo cut).
compiler/rapidc_v6: rapid
	ln -sf ../rapid $@

# What one/ tests link with: everything of the compiler except the CLI driver main.
ONE_SRCS := $(filter-out compiler/driver.c,$(RAPIDC_SRCS))
# A package's tests are programs of one file, test_*.c, or, if there is a main.c, one program of all files: test_all.
# without.txt beside them names the sources whose place the programs' own stand-ins take. Stubs always
# stay: they are weak, and what is left calls them.
ONE_WHOLE := $(patsubst %/main.c,%,$(wildcard tests/one/*/main.c))
ONE_SINGLE := $(filter-out $(addsuffix /%,$(ONE_WHOLE)),$(wildcard tests/one/*/test_*.c))
ONE_UNITS := $(patsubst %.c,$(OUT)/%,$(ONE_SINGLE))

one_test: $(OUT)/one_test $(ONE_UNITS) $(patsubst %,$(OUT)/%/test_all,$(ONE_WHOLE))

$(OUT)/one_test: $(OUT)/tests/one_test.o $(call objects,$(ONE_SRCS))
	@echo "ld $@"
	@$(CC) $(SANFLAGS) $(LDFLAGS) -o $@ $^

define single_programs
$(patsubst %.c,$(OUT)/%,$(filter $(1)/%,$(ONE_SINGLE))): %: %.o $(call objects,$(filter-out $(filter-out %_stubs.c,$(wildcard $(shell cat $(1)/without.txt 2>/dev/null))),$(ONE_SRCS)))
	@echo "ld $$@"
	@$$(CC) $$(SANFLAGS) $$(LDFLAGS) -o $$@ $$^
endef
$(foreach package,$(sort $(patsubst %/,%,$(dir $(ONE_SINGLE)))),$(eval $(call single_programs,$(package))))

define whole_program
$(OUT)/$(1)/test_all: $(call objects,$(wildcard $(1)/*.c) $(filter-out $(filter-out %_stubs.c,$(wildcard $(shell cat $(1)/without.txt 2>/dev/null))),$(ONE_SRCS)))
	@echo "ld $$@"
	@$$(CC) $$(SANFLAGS) $$(LDFLAGS) -o $$@ $$^
endef
$(foreach package,$(ONE_WHOLE),$(eval $(call whole_program,$(package))))

-include $(patsubst %.c,$(OUT)/%.d,$(RAPIDC_SRCS) $(RAPID_BUILD_ONLY_SRCS) $(RAPID_LD_ONLY_SRCS) $(RAPID_SDK_ONLY_SRCS) tools/rapid_cli.c tests/one_test.c $(ONE_SINGLE) $(wildcard $(addsuffix /*.c,$(ONE_WHOLE)))) $(RAPID_RENAMED_OBJS:.o=.d)

tools/rapidc-build: $(BUILD_SRCS) build/flavor
	$(CC) $(CFLAGS) $(SANFLAGS) -Wframe-larger-than=65536 -DRAPIDC_BUILD_MAIN -Icompiler -pthread -o $@ $(filter %.c,$^) -lz $(CS_LDFLAGS)

tools/sdk_image_build: $(SDK_IMAGE_BUILD_SRCS)
	$(CC) $(CFLAGS) -Wframe-larger-than=65536 -o $@ $^

SDK_COMPARE_SRCS := tools/sdk_image_compare.c sdk/sdk_image.c sdk/sdk_image_ast.c sdk/sdk_build.c compiler/arena.c compiler/ast.c

tools/sdk_image_compare: $(SDK_COMPARE_SRCS)
	$(CC) $(CFLAGS) -Wframe-larger-than=65536 -o $@ $^

SDK_VERIFY_SRCS := tools/verify_sdk_abi.c sdk/sdk_image.c sdk/sdk_image_ast.c sdk/sdk_build.c compiler/arena.c compiler/ast.c

tools/verify_sdk_abi: $(SDK_VERIFY_SRCS)
	$(CC) $(CFLAGS) -Wframe-larger-than=65536 -o $@ $^

# make sdk-image SDK_WORK=<extracted files> SDK_IMAGE=<file>
# The new image replaces the one before it only when it lost nothing without a reason in sdk/sdk_image_losses.tsv.
SDK_TARGET ?= arm64-apple-ios27.3-simulator
sdk-image: tools/sdk_image_build tools/sdk_image_compare
	@test -n "$(SDK_WORK)" && test -n "$(SDK_IMAGE)" || { echo "usage: make sdk-image SDK_WORK=<directory> SDK_IMAGE=<file>"; exit 2; }
	tools/sdk_image_build $(SDK_WORK) $(SDK_TARGET) $(SDK_IMAGE).new
	@if [ -f $(SDK_IMAGE) ]; then tools/sdk_image_compare $(SDK_IMAGE) $(SDK_IMAGE).new sdk/sdk_image_losses.tsv; \
	else echo "no image before this one: nothing to compare"; fi
	mv -f $(SDK_IMAGE).new.report.tsv $(SDK_IMAGE).report.tsv
	mv -f $(SDK_IMAGE).new $(SDK_IMAGE)

tools/sdk_extract: $(SDK_EXTRACT_SRCS)
	$(CC) $(CFLAGS) -Wframe-larger-than=65536 -o $@ $^

tools/swift_comb_test: tools/swift_comb_test.c
	$(CC) $(CFLAGS) -pthread -o $@ $<

tests/test_ext_rapidc_build: tests/test_ext_rapidc_build.c $(BUILD_SRCS)
	$(CC) $(CFLAGS) -Wframe-larger-than=65536 -Icompiler -pthread -o $@ $^ -lz $(CS_LDFLAGS)

symmaps:
	python3 linker/build_ios_symmap.py -o linker/ios_sim_symmap.bin
	python3 sdk/build_swift_sdk.py -o sdk/ios_sim_swift_sdk.bin

DIST_VERSION ?= 1.0.0
DIST_OUT ?= dist
DIST_REF ?= HEAD

dist:
	./scripts/cut-release.sh --version "$(DIST_VERSION)" --out "$(DIST_OUT)" --ref "$(DIST_REF)"

dist-check:
	./scripts/cut-release.sh --version "$(DIST_VERSION)" --out "$(DIST_OUT)" --ref "$(DIST_REF)" --check-only

clean:
	rm -rf build/obj build/san build/tsan
	rm -f rapid linker/rapid-ld compiler/parse_audit sdk/test_sdk_rapidmod compiler/rapidc_v6 tests/test_wave3d tests/test_wave4c tools/rapidc-build tools/sdk_image_build tools/sdk_extract tools/sdk_image_compare tools/verify_sdk_abi tools/swift_comb_test tests/test_ext_rapidc_build
