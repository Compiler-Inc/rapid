# The SDK image

`sdk/sdk_image.h` is the only interface readers use. One file per target, built on a machine
that has the SDK, never committed. Users generate local images under `~/.cache/rapid/` with:

    rapid sdk init --platform macos           # ~/.cache/rapid/sdk-macos-format6.img
    rapid sdk init --platform ios-simulator   # ~/.cache/rapid/sdk-ios-format6.img
    rapid sdk init --platform ios             # ~/.cache/rapid/sdk-iphoneos-format6.img

Under the hood, `rapid sdk init` drives:

    tools/sdk_extract.c  (one process per module, in parallel, cached)
        sdk/extract_swift.c    <M>.swiftinterface, <M>.decls.tsv
        sdk/extract_clang.c    <M>.clang.swift, <M>.clang.tsv, <M>.facts.tsv
        sdk/extract_symbols.c  <M>.symbols.tsv, modules.tsv
    tools/sdk_image_build.c  (one process, a few seconds for everything)
        parses the text with compiler/parser.c, joins the facts, resolves names, builds the
        indexes, writes the image

Everything is C23. The stock tools are only asked for facts that no text file states (mangled
names, how a header declaration looks in Swift, type encodings, layouts); their output is read
as a stream and never loaded whole by a script.

## Work directory: the contract between the parts
All files are UTF-8. TSV: one header line `#name<TAB>...`, tab separated, `\t \n \\` escaped, an
empty field means "not known". Rows of unknown first column are an error, never skipped.

* `modules.tsv`: the first line is `#sdk<TAB><build number>` (ProductBuildVersion in the SDK's
  System/Library/CoreServices/SystemVersion.plist), then the header line. Columns: name, abi_name, flags(swift,clang,overlay,resilient), link_name, install_name,
  is_framework, exports(,), overlay_of(`A+B`), interface_flags, links(`framework:X` or `library:x`, comma separated, with `:part` behind it where `import M` does not name it, or `:as:Y` where Y is named in its place if Y is linked too, the one with
  its Swift symbols first; the image has them all, and marks the one that is always loaded, which is `-module-link-name` of an
  interface with `-autolink-force-load`). What was left out is in `modules.notes.tsv`.
* `<M>.swiftinterface`: exact copy of the interface, byte offsets are the key for the next file.
* `<M>.decls.tsv` (stock compiler's tree dump): start, end (byte offsets of the declaration),
  kind, name (`f(_:to:)`), usr, extended_usr, interface_type (mangled), flags(designated,
  convenience,implicit,static,...), access, generic_signature, requirement_signature,
  conformances, params. All types are mangled. A signature is `<params>|<requirements>`, both
  separated by spaces, a requirement is `kind:first:second`: `$sxD|conforms_to:$sxD:s:SQ`.
  Conformances are `source:protocol+flags`: `explicit:s:SQ implied:s:s8SendableP+unchecked`.
  Implicit members get start=end=offset of the containing declaration, and only they have
  params: `label:name:type+flags`.
* `<M>.clang.swift`: the synthesized interface with all submodules, fully qualified type names. An
  alias that is shown but not found in a program that imports its module (`Darwin.Fixed`) is
  replaced by the type it stands for, here and in `<M>.clang.tsv`, and has no row of its own.
* `<M>.clang.tsv`: path (`UIView.animate(withDuration:animations:)`), kind, static, usr (`c:...`),
  declaration text, mangled (types only), origin (`clang`; `import`: a member that importing adds;
  `swift`: of the Swift part of the module), conformances (usrs, space separated), generics,
  module (the one the declaration extends or is in), available, inherits, mode6. Notes beside a
  header can give a declaration another name in Swift 6 mode: `mode6` is its own name there
  (`__NWPath`), `?` when it is not known, empty when it is the same. In the image such a
  declaration has the flag SDK_DECL_MODE_NAME and both names (see "File format"). The table also has what the
  synthesized interface leaves out: explicit submodules, and C names that only the facts table
  names and the compiler accepts. The loader writes trees for those from the declaration text. So run
  the part `clang` after the part `facts`; without facts the C names are left out with a message.
* The inits that a header class inherits are in no table. sdk_inherit_inits makes them: each class has a declaration for
  each init that Swift gives it, with the flag SDK_DECL_IMPLICIT, the class as `parent`, `nominal` and result, no
  mangled name, and the usr and foreign facts of the original. A lookup by usr gives the original. First the inits
  of the class, then those of its superclass, then those of the protocols that it states, each selector once. When the
  class marks a designated init, those of the superclass become convenience inits. One that comes from a protocol is
  `required` and stays designated. A copy of an init in a category of another module belongs to that module when the
  module of the class does not import it. A factory that returns its class by name (`+ (NSValue *)value...`) is not
  copied: stock finds it in the superclass and calls that one. An init that Swift does not see hides the inherited one
  only when it is in the @interface itself (SDK_FOREIGN_HIDES in the facts), not in a category, and not after a factory
  with the same Swift name.
* SDK_DECL_MAIN_ACTOR says what stock decides, not only what the text says. The class of a header has it from its
  superclass too (`NSButton` from `NSView`: headers of macOS mark only the first class), unless it is `nonisolated`
  or on another actor. Its members have it, except for `nonisolated` ones, one that overrides a member which is on no
  actor, enumerators, macros, constants with a value in the header, and names of notifications. An `@IBAction` method
  always has it. sdk_actor_check asks stock about all members of a module.
* Two modules can have headers with the same type (`IOSurfaceRef` in CoreGraphics and IOSurface). It is declared once,
  in the module that is loaded first; modules in SubFrameworks are loaded last. The other module has a typealias to
  it without a usr, and only the members that the first one does not have.
* `<M>.symbols.tsv`: symbol, library (install name to record), flags(weak,tls,ld,reexport), about. Every
  exported symbol of the libraries in `links`. `ld`: a linker directive for this platform or for
  all. `reexport`: not a symbol but the install name of a library that `library` re-exports.
  `about`, from the demangler: "M.T: M.Q" for a conformance (`Mc`, `WP`; the type
  without generic arguments), the name of a protocol
  (`Mp`) or associated type (`Tl`), "P: Q" for a base conformance (`Tb`).
* `<M>.mangled.tsv`: usr, mangled name, stored, from the digester, for modules with an interface. The two
  differ where a type in the name has moved: `s:...14CoreFoundation7CGFloatV` is
  `$s...12CoreGraphics7CGFloatV` in symbols. sdk_bind_symbols corrects `mangled` with it.
  `stored`: the number of a field of a type with fixed layout, `+` for another stored property.
* `<M>.opaque.tsv`: usr, the mangled result type behind `some` of an inlinable body; empty when the
  branches of the body differ.
* `<M>.facts.tsv`: usr plus the fields of SdkForeign in header order, then `struct_fields`. Rows are
  sorted by usr (bytes), each once. `kind`, `flags` and `value_kind` are the numbers of sdk_image.h.
  `int_value` has the sign of its C type: an unsigned 64-bit value is written in full, so read it with
  strtoull. `struct_fields` has the usr of each field, with commas. A field without a name has the key
  `<usr of the record>@FI@#<index>`, and its members have rows as `<usr of the record>@<name>` too; the second unnamed record inside one record has `#2` after its usr. A C function that is the
  getter of a property (`swift_name("getter:...")`) has the C name of its setter function in `setter`.
  `c_body` is the function's syntax tree printed as C on one line. clang does not print the statements of a block
  or the versions of `@available`; such a body is the written text, or empty with a row `body` in the report when
  it has macros. A parameter without a name is empty in `c_params`. In `c_type` the attribute of a vector result
  stands behind the parameters, and `float * __attribute__((ext_vector_type(4)))` is a pointer to a vector.
* `<M>.facts.report.tsv`: what, name, why. What of the headers gave no row, the submodules, and
  what the bodies of inline functions name (`body uses`, usr of the function, usr). When the module cannot be
  read there is no facts file and a row `refused` with the reason.
* `<M>.symbols.tsv`: symbol, library. Every exported symbol of the module's library.

One work directory is for one SDK, and everything about a platform comes from the target: `arm64-apple-macos27.3` or
`arm64-apple-ios27.3-simulator`, with the version. The macOS SDK has interfaces for arm64e only, and those are taken
for arm64. Some modules cannot be imported by name; they are in `modules.notes.tsv` and have no tables, and the builder
needs `--allow-missing` for them. It names each one in the report.

A module without `<M>.clang.swift` gives a report row "module" and no declarations.

Members that a module adds to a generic type of another module: the loader sees one module at a
time, so it does not know the parameters of that type. Such a declaration has the flag
SDK_DECL_GENERICS_UNKNOWN, `generics` is NULL and the report has a row "generics" with its name. Its
container is an extension whose extended type is not declared in this module. The part that
resolves names sees all modules: it takes the parameters from the extended type and clears the flag.

A declaration that cannot be joined is reported with its reason. The build prints for every
module: declarations read, joined, without usr, unresolved names. It fails when a parse fails or
a table would drop an entry; unresolved names are listed in `<out>.report.tsv`.

## File format
Little endian, 8-byte aligned sections, all references are 32-bit offsets or ids, one string
table (each string once, zero-terminated, with its length in front). Trees are encoded in
preorder as varints; a tree's strings are string table offsets, so a StrView points into the
mapping. Records are bounds-checked when read, and the header holds the length and a checksum of
the section table. A damaged file must give an error or empty results, never a crash.

`SdkModule.imports` is what the module's Swift interface imports, for bodies of the library: such a
body sees its module, `imports` and all that these re-export, which is `sdk_scope_create` with the
module and its imports. What only its headers import is left out, since Swift does not see it. Of the
attributes only `@_exported` is kept (as `exports`): the interfaces have no others than
`@preconcurrency`, which only quiets diagnostics, and access levels, which hide no names.

API notes give some header declarations another name in Swift 6 mode. Such a declaration has one id,
the flag SDK_DECL_MODE_NAME and a second name, by `name_6` and `full_name_6` in the build; the
lookups find it under both, and `sdk_name_in_mode` tells which holds. The flag without a second
name means that the name in Swift 6 mode is not known.

## When it is made
Once per SDK build, never while a program is compiled. The image holds the SDK's build number;
`sdk_image_matches` refuses another SDK with a message that names both. The build prints its total
time and the size of the file.

A new image replaces the one before it with `make sdk-image`, which compares the two. It stops at
every declaration, name, symbol or conformance that is gone and not in `sdk/sdk_image_losses.tsv`
with a reason.

## Opening
The file is mapped private, so that an open image stays as it is when somebody cuts, overwrites or
replaces the file. A shared mapping only survives the replacing.

The first open in a process takes 0.4 to 1.2 ms for 144 MB, nearly all of it in `mmap`; the checks
of the header and the sections do not show. Measured on macOS 27, not read in the kernel's source:
* The time grows with the pages of the file that are in the system's cache, not with the length
  that is mapped. 64 MB in the cache: 0.4 ms. The same 64 MB not in the cache: 0.01 ms. Only
  16 KB of the 144 MB file: 0.9 ms. So mapping only the needed sections does not help.
* A shared mapping takes 0.01 ms, and so does a second private one in the same process.

What could help is a smaller file, or two: a small one with what every compilation reads (strings,
records, indexes) and one with the trees and bodies, mapped when the first tree is asked for. Not
tried. It would have to be measured with the pages that a real compilation touches.
