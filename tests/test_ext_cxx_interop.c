#include "../compiler/cxx_interop.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static unsigned checks, failures;

#define CHECK(expr) do { \
    checks++; \
    if (!(expr)) { \
        fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); \
        failures++; \
    } \
} while (0)

static bool same(const char *a, const char *b) {
    return a && b && !strcmp(a, b);
}

/* The native probe uses the same declarations as the importer. Its definitions
 * force every symbol below to be emitted even without a call site. */
static const char declarations[] =
    "#include <string>\n"
    "#include <vector>\n"
    "#include <optional>\n"
    "namespace geo {\n"
    "  struct Point { double x, y; };\n"
    "  enum class Mode : unsigned short { Near, Far };\n"
    "  class Meter {\n"
    "  public:\n"
    "    explicit Meter(int seed);\n"
    "    ~Meter();\n"
    "    int read() const noexcept;\n"
    "    void move(int distance) &;\n"
    "    void move(int distance) &&;\n"
    "    static void reset(bool hard = false);\n"
    "    int operator()(int value) const;\n"
    "  };\n"
    "  int sum(int a, int b);\n"
    "  double sum(double a, double b);\n"
    "  void mix(const Point& a, const Point& b);\n"
    "  void axes(const double *x, const double *y);\n"
    "  void take(Mode mode);\n"
    "  void log(const char *fmt, ...);\n"
    "  void label(const std::string& s);\n"
    "  void list(const std::vector<int>& v);\n"
    "  void maybe(const std::optional<int>& result);\n"
    "  namespace nested { int echo(int, unsigned int); }\n"
    "}\n";

static const char definitions[] =
    "namespace geo {\n"
    "  Meter::Meter(int) {}\n"
    "  Meter::~Meter() {}\n"
    "  int Meter::read() const noexcept { return 0; }\n"
    "  void Meter::move(int) & {}\n"
    "  void Meter::move(int) && {}\n"
    "  void Meter::reset(bool) {}\n"
    "  int Meter::operator()(int v) const { return v; }\n"
    "  int sum(int a, int b) { return a + b; }\n"
    "  double sum(double a, double b) { return a + b; }\n"
    "  void mix(const Point&, const Point&) {}\n"
    "  void axes(const double*, const double*) {}\n"
    "  void take(Mode) {}\n"
    "  void log(const char*, ...) {}\n"
    "  void label(const std::string&) {}\n"
    "  void list(const std::vector<int>&) {}\n"
    "  void maybe(const std::optional<int>&) {}\n"
    "  namespace nested { int echo(int a, unsigned int) { return a; } }\n"
    "}\n"
    "static_assert(sizeof(geo::Point) == 16 && alignof(geo::Point) == 8);\n"
    "static_assert(sizeof(geo::Mode) == 2);\n"
    "static_assert(sizeof(std::string) == 24 && sizeof(std::vector<int>) == 24);\n"
    "static_assert(sizeof(std::optional<int>) == 8);\n";

typedef struct Symbol {
    const char *name;
    size_t overload;
    CxxVariant variant;
    const char *expected;
} Symbol;

static const Symbol symbols[] = {
    {"geo::Meter::Meter", 0, CXX_COMPLETE, "_ZN3geo5MeterC1Ei"},
    {"geo::Meter::Meter", 0, CXX_BASE, "_ZN3geo5MeterC2Ei"},
    {"geo::Meter::~Meter", 0, CXX_COMPLETE, "_ZN3geo5MeterD1Ev"},
    {"geo::Meter::~Meter", 0, CXX_BASE, "_ZN3geo5MeterD2Ev"},
    {"geo::Meter::read", 0, CXX_COMPLETE, "_ZNK3geo5Meter4readEv"},
    {"geo::Meter::move", 0, CXX_COMPLETE, "_ZNR3geo5Meter4moveEi"},
    {"geo::Meter::move", 1, CXX_COMPLETE, "_ZNO3geo5Meter4moveEi"},
    {"geo::Meter::reset", 0, CXX_COMPLETE, "_ZN3geo5Meter5resetEb"},
    {"geo::Meter::operator()", 0, CXX_COMPLETE, "_ZNK3geo5MeterclEi"},
    {"geo::sum", 0, CXX_COMPLETE, "_ZN3geo3sumEii"},
    {"geo::sum", 1, CXX_COMPLETE, "_ZN3geo3sumEdd"},
    {"geo::mix", 0, CXX_COMPLETE, "_ZN3geo3mixERKNS_5PointES2_"},
    {"geo::axes", 0, CXX_COMPLETE, "_ZN3geo4axesEPKdS1_"},
    {"geo::take", 0, CXX_COMPLETE, "_ZN3geo4takeENS_4ModeE"},
    {"geo::log", 0, CXX_COMPLETE, "_ZN3geo3logEPKcz"},
    {"geo::label", 0, CXX_COMPLETE,
     "_ZN3geo5labelERKNSt3__112basic_stringIcNS0_11char_traitsIcEENS0_9allocatorIcEEEE"},
    {"geo::list", 0, CXX_COMPLETE, "_ZN3geo4listERKNSt3__16vectorIiNS0_9allocatorIiEEEE"},
    {"geo::maybe", 0, CXX_COMPLETE, "_ZN3geo5maybeERKNSt3__18optionalIiEE"},
    {"geo::nested::echo", 0, CXX_COMPLETE, "_ZN3geo6nested4echoEij"}
};

static void check_symbols(const CxxModule *m, bool print) {
    for (size_t i = 0; i < sizeof(symbols) / sizeof(symbols[0]); i++) {
        const Symbol *s = &symbols[i];
        const CxxFunction *fn = cxx_find_function(m, s->name, s->overload);
        if (!fn) fprintf(stderr, "missing %s overload %zu\n", s->name, s->overload);
        CHECK(fn);
        if (!fn) continue;
        char out[512] = "";
        bool ok = cxx_mangle(fn, s->variant, out, sizeof(out));
        if (ok && print) puts(out);
        if (!ok || strcmp(out, s->expected))
            fprintf(stderr, "%s expected %s, got %s\n", s->name, s->expected, ok ? out : "<failed>");
        CHECK(ok && !strcmp(out, s->expected));
        if (!print) {
            out[0] = '!';
            CHECK(!cxx_mangle(fn, s->variant, out, strlen(s->expected)) && !out[0]);
            CHECK(cxx_mangle(fn, s->variant, out, strlen(s->expected) + 1) && !strcmp(out, s->expected));
        }
    }
}

static void check_declarations(const CxxModule *m) {
    CHECK(cxx_namespace_count(m) == 2);
    CHECK(same(cxx_namespace_at(m, 0), "geo"));
    CHECK(same(cxx_namespace_at(m, 1), "geo::nested"));
    CHECK(!cxx_namespace_at(m, cxx_namespace_count(m)));
    CHECK(cxx_enum_count(m) == 1 && cxx_enum_at(m, 0) == cxx_find_enum(m, "geo::Mode"));
    CHECK(!cxx_enum_at(m, 1));
    CHECK(cxx_record_count(m) == 2 && cxx_record_at(m, 0) == cxx_find_record(m, "geo::Point"));
    CHECK(!cxx_record_at(m, 2));
    CHECK(!cxx_find_record(m, "geo::Unknown"));
    CHECK(!cxx_find_function(m, "geo::sum", 2));
    CHECK(!cxx_function_at(m, cxx_function_count(m)));
    const CxxRecord *p = cxx_find_record(m, "geo::Point");
    CHECK(p && p->layout_known && p->size == 16 && p->align == 8 && p->field_count == 2);
    const CxxRecord *c = cxx_find_record(m, "geo::Meter");
    CHECK(c && c->is_class && c->method_count == 7);
    const CxxFunction *fn = cxx_find_function(m, "geo::Meter::Meter", 0);
    CHECK(fn && fn->kind == CXX_CONSTRUCTOR && fn->access == CXX_PUBLIC);
    fn = cxx_find_function(m, "geo::Meter::~Meter", 0);
    CHECK(fn && fn->kind == CXX_DESTRUCTOR);
    fn = cxx_find_function(m, "geo::Meter::read", 0);
    CHECK(fn && fn->kind == CXX_METHOD && fn->is_const && fn->is_noexcept);
    CHECK(fn && same(fn->owner, "geo::Meter") && fn->vtable_slot == SIZE_MAX);
    fn = cxx_find_function(m, "geo::Meter::move", 0);
    CHECK(fn && fn->ref_qualifier == CXX_LVALUE);
    fn = cxx_find_function(m, "geo::Meter::move", 1);
    CHECK(fn && fn->ref_qualifier == CXX_RVALUE);
    fn = cxx_find_function(m, "geo::Meter::reset", 0);
    CHECK(fn && fn->is_static && fn->param_count == 1 && fn->params[0].has_default);
    CHECK(fn && fn->param_count == 1 && same(fn->params[0].name, "hard"));
    fn = cxx_find_function(m, "geo::log", 0);
    CHECK(fn && fn->kind == CXX_FREE && fn->is_variadic && fn->param_count == 1);
}

static const char layout_source[] =
    "namespace kit {\n"
    "using Count = unsigned int;\n"
    "enum class Mark : unsigned short { First = 0x10, Next, Last = 31 };\n"
    "enum Delta { Minus = -2, Zero = 0, One };\n"
    "struct Pair { int x; int y; };\n"
    "struct Block { char lead; Pair pair; unsigned short codes[3]; double weight; };\n"
    "struct Triple { double x; double y; double z; };\n"
    "struct Small { explicit Small(int v); int value; };\n"
    "struct Resource { long id; ~Resource(); };\n"
    "class Base {\n"
    "    int seed;\n"
    "  protected: char tag;\n"
    "  public: virtual int width() const = 0; virtual ~Base();\n"
    "    int initial() const { return seed; }\n"
    "};\n"
    "class Derived : public Base {\n"
    "  public: int width() const override; virtual void flush(); unsigned short bits;\n"
    "};\n"
    "struct Factory {\n"
    "  Pair copy() const;\n"
    "  Block make() const;\n"
    "  static Block collect();\n"
    "  Resource open();\n"
    "  Triple triple();\n"
    "};\n"
    "template <typename T> struct Box { T value; };\n"
    "template struct Box<int>;\n"
    "template <> struct Box<bool> { unsigned bits; };\n"
    "struct Item { Box<int> data; Box<bool> flags; Count count; };\n"
    "void setCount(Count n);\n"
    "void put(Box<int> x);\n"
    "}\n"
    "extern \"C\" int plain(int value);\n";

static void check_records(const CxxModule *m) {
    const CxxEnum *mark = cxx_find_enum(m, "kit::Mark");
    CHECK(mark && mark->is_scoped && mark->case_count == 3);
    if (mark && mark->case_count == 3) {
        CHECK(same(mark->cases[1].name, "Next") && mark->cases[1].value == 17);
        CHECK(mark->cases[2].value == 31);
    }
    const CxxEnum *delta = cxx_find_enum(m, "kit::Delta");
    CHECK(delta && !delta->is_scoped && delta->case_count == 3 &&
          delta->cases[0].value == -2 && delta->cases[2].value == 1);
    const CxxRecord *b = cxx_find_record(m, "kit::Block");
    CHECK(b && b->layout_known && b->is_trivial && b->align == 8 && b->size == 32);
    CHECK(b && b->field_count == 4);
    if (b && b->field_count == 4) {
        CHECK(b->fields[0].access == CXX_PUBLIC && b->fields[0].offset == 0);
        CHECK(b->fields[1].offset == 4 && b->fields[1].size == 8);
        CHECK(b->fields[2].offset == 12 && b->fields[2].array_count == 3 && b->fields[2].size == 6);
        CHECK(b->fields[3].offset == 24 && b->fields[3].align == 8);
    }
    const CxxRecord *box = cxx_find_record(m, "kit::Box");
    CHECK(box && box->template_count == 1 && same(box->template_params[0], "T"));
    box = cxx_find_record(m, "kit::Box<int>");
    CHECK(box && box->layout_known && box->size == 4 && box->field_count == 1 &&
          same(box->fields[0].name, "value"));
    box = cxx_find_record(m, "kit::Box<bool>");
    CHECK(box && box->layout_known && box->size == 4 && box->field_count == 1 &&
          same(box->fields[0].name, "bits"));
    const CxxRecord *item = cxx_find_record(m, "kit::Item");
    CHECK(item && item->layout_known && item->size == 12);
    char buf[64];
    const CxxFunction *f = cxx_find_function(m, "kit::setCount", 0);
    CHECK(f && cxx_mangle(f, CXX_COMPLETE, buf, sizeof(buf)) && !strcmp(buf, "_ZN3kit8setCountEj"));
    f = cxx_find_function(m, "kit::put", 0);
    CHECK(f && cxx_mangle(f, CXX_COMPLETE, buf, sizeof(buf)) && !strcmp(buf, "_ZN3kit3putENS_3BoxIiEE"));
    f = cxx_find_function(m, "plain", 0);
    CHECK(f && f->is_extern_c && cxx_mangle(f, CXX_COMPLETE, buf, sizeof(buf)) && !strcmp(buf, "plain"));
}

static void check_virtuals(const CxxModule *m) {
    const CxxRecord *base = cxx_find_record(m, "kit::Base");
    CHECK(base && base->layout_known && base->is_abstract && base->has_vptr);
    CHECK(base && base->size == 16 && base->align == 8 && base->vtable_count == 3);
    CHECK(base && base->field_count == 2 && base->fields[0].access == CXX_PRIVATE &&
          base->fields[0].offset == 8 && base->fields[1].access == CXX_PROTECTED &&
          base->fields[1].offset == 12);
    const CxxFunction *f = cxx_find_function(m, "kit::Base::width", 0);
    CHECK(f && f->is_pure && f->is_virtual && f->vtable_slot == 0);
    f = cxx_find_function(m, "kit::Base::~Base", 0);
    char buf[64];
    CHECK(f && f->is_virtual && f->vtable_slot == 1 &&
          cxx_mangle(f, CXX_DELETING, buf, sizeof(buf)) && !strcmp(buf, "_ZN3kit4BaseD0Ev"));
    const CxxRecord *derived = cxx_find_record(m, "kit::Derived");
    CHECK(derived && derived->layout_known && derived->has_vptr && !derived->is_abstract);
    CHECK(derived && derived->base_count == 1 && derived->bases[0].offset == 0 &&
          derived->bases[0].access == CXX_PUBLIC);
    CHECK(derived && derived->field_count == 1 && derived->fields[0].offset == 14 && derived->size == 16);
    f = cxx_find_function(m, "kit::Derived::width", 0);
    CHECK(f && f->is_override && f->vtable_slot == 0);
    CHECK(derived && derived->vtable_count == 4 && derived->vtable &&
          cxx_function_at(m, derived->vtable[0]) == f);
    f = cxx_find_function(m, "kit::Derived::flush", 0);
    CHECK(f && f->is_virtual && f->vtable_slot == 3);
}

static void check_abi(const CxxModule *m) {
    CxxTypeABI t;
    CHECK(cxx_type_abi(m, "kit::Mark", &t) && t.size == 2 && t.align == 2);
    CHECK(cxx_type_abi(m, "kit::Small", &t) && !t.is_trivial && t.trivial_for_calls &&
          t.pass == CXX_PASS_INTEGER);
    CHECK(cxx_type_abi(m, "kit::Resource", &t) && t.size == 8 && !t.trivial_for_calls &&
          t.pass == CXX_PASS_INDIRECT);
    CHECK(cxx_type_abi(m, "kit::Block", &t) && t.trivial_for_calls && t.pass == CXX_PASS_INDIRECT);
    CHECK(cxx_type_abi(m, "const kit::Block&", &t) && t.pass == CXX_PASS_REFERENCE && t.size == 8);
    CHECK(cxx_type_abi(m, "kit::Triple", &t) && t.pass == CXX_PASS_HFA && t.register_count == 3);
    CHECK(cxx_type_abi(m, "std::string", &t) && t.size == 24 && t.align == 8 &&
          !t.trivial_for_calls && t.pass == CXX_PASS_INDIRECT);
    CHECK(cxx_type_abi(m, "std::vector<int>", &t) && t.size == 24 && t.align == 8 &&
          !t.trivial_for_calls);
    CHECK(cxx_type_abi(m, "std::optional<int>", &t) && t.size == 8 && t.align == 4 &&
          t.payload_offset == 0 && t.tag_offset == 4 && t.trivial_for_calls);
    CHECK(cxx_type_abi(m, "std::string", &t) && t.storage == CXX_STORAGE_STRING &&
          t.inline_capacity == 22 && t.tag_offset == 23 && t.long_mask == 128);
    CHECK(cxx_type_abi(m, "std::vector<double>", &t) && t.storage == CXX_STORAGE_VECTOR &&
          t.data_offset == 0 && t.size_offset == 8 && t.capacity_offset == 16);
    CHECK(cxx_type_abi(m, "std::optional<std::string>", &t) &&
          t.storage == CXX_STORAGE_OPTIONAL && t.tag_offset == 24 && t.size == 32);
    CHECK(!cxx_type_abi(m, "kit::Missing", &t));
    CxxCallABI call;
    const CxxFunction *f = cxx_find_function(m, "kit::Factory::copy", 0);
    CHECK(f && cxx_call_abi(m, f, &call) && call.has_this && call.this_register == 0 &&
          !call.indirect_result && call.result.pass == CXX_PASS_INTEGER);
    f = cxx_find_function(m, "kit::Factory::make", 0);
    CHECK(f && cxx_call_abi(m, f, &call) && call.this_register == 0 &&
          call.indirect_result && call.result_register == 8);
    f = cxx_find_function(m, "kit::Factory::collect", 0);
    CHECK(f && cxx_call_abi(m, f, &call) && !call.has_this && call.this_register == -1 &&
          call.indirect_result && call.result_register == 8);
    f = cxx_find_function(m, "kit::Factory::open", 0);
    CHECK(f && cxx_call_abi(m, f, &call) && call.indirect_result && call.result_register == 8);
    f = cxx_find_function(m, "kit::Factory::triple", 0);
    CHECK(f && cxx_call_abi(m, f, &call) && !call.indirect_result && call.result.register_count == 3);
}

static void check_layouts(void) {
    char *input = malloc(sizeof(layout_source));
    CHECK(input);
    if (!input) return;
    memcpy(input, layout_source, sizeof(layout_source));
    CxxModule *m = cxx_parse(input, sizeof(layout_source) - 1);
    free(input);
    CHECK(m);
    if (!m) return;
    check_records(m);
    check_virtuals(m);
    check_abi(m);
    cxx_free(m);
}

static const char templates[] =
    "namespace math::linear {\n"
    "struct V { float x,y; };\n"
    "template<class T,int N> struct Pack { T values[N]; T get(int i) const { return values[i]; } };\n"
    "template struct Pack<long,4>;\n"
    "template<typename T> T identity(T x) {return x;}\n"
    "template int identity<int>(int);\n"
    "struct Object {\n"
    "    bool operator==(const Object&) const;\n"
    "    int operator[](int) const;\n"
    "    operator bool() const;\n"
    "    V operator+(const V&) const;\n"
    "    void refs(V*, const V*, V* const, const V&, const V&&);\n"
    "    void input(const std::string&, const std::string&, std::vector<V> const&);\n"
    "};\n"
    "bool Object::operator==(const Object&) const {return true;}\n"
    "int Object::operator[](int i) const {return i;}\n"
    "Object::operator bool() const {return true;}\n"
    "V Object::operator+(const V& v) const {return v;}\n"
    "void Object::refs(V*, const V*, V* const, const V&, const V&&){}\n"
    "void Object::input(const std::string&, const std::string&, std::vector<V> const&) {}\n"
    "void tagged(Pack<long,4> const&,Pack<long,4>) {}\n"
    "void numbers(signed char, unsigned char, unsigned short, long, long long, unsigned long long, long double) {}\n"
    "void vectors(std::vector<std::string> const&,std::vector<std::string> const&) {}\n"
    "void nested(std::optional<std::vector<int>>) {}\n"
    "void pointer(void (*)(int), int [][4]) {}\n"
    "struct Initialized { int count = 1; };\n"
    "struct alignas(16) Aligned { char c; int value; };\n"
    "using Word = Pack<unsigned short,8>;\n"
    "static_assert(sizeof(Word) == 16 && sizeof(Aligned) == 16);\n"
    "}\n";

static void check_templates(bool print) {
    CxxModule *m = cxx_parse(templates, sizeof(templates) - 1);
    CHECK(m);
    if (!m) return;
    const CxxRecord *pack = cxx_find_record(m, "math::linear::Pack<long, 4>");
    CHECK(pack && pack->layout_known && pack->size == 32 && pack->field_count == 1 &&
          pack->fields[0].array_count == 4);
    const CxxRecord *init = cxx_find_record(m, "math::linear::Initialized");
    CHECK(init && init->layout_known && !init->is_trivial && init->trivial_for_calls);
    CxxTypeABI type;
    CHECK(cxx_type_abi(m, "math::linear::Word", &type) && type.size == 16 && type.align == 2);
    CHECK(cxx_type_abi(m, "math::linear::Aligned", &type) && type.size == 16 && type.align == 16);
    const CxxFunction *identity = cxx_find_function(m, "math::linear::identity<int>", 0);
    CxxCallABI call;
    CHECK(identity && cxx_call_abi(m, identity, &call) && call.result.size == 4);
    unsigned concrete = 0;
    for (size_t i = 0; i < cxx_function_count(m); i++) {
        const CxxFunction *f = cxx_function_at(m, i);
        char symbol[512];
        bool ok = cxx_mangle(f, CXX_COMPLETE, symbol, sizeof(symbol));
        CHECK(ok != f->is_dependent);
        if (!ok) continue;
        concrete++;
        if (print) puts(symbol);
        if (f == identity) CHECK(!strcmp(symbol, "_ZN4math6linear8identityIiEET_S2_"));
        if (same(f->name, "operator==")) CHECK(!strcmp(symbol, "_ZNK4math6linear6ObjecteqERKS1_"));
        if (same(f->name, "get")) CHECK(!strcmp(symbol, "_ZNK4math6linear4PackIlLi4EE3getEi") ||
                                        !strcmp(symbol, "_ZNK4math6linear4PackItLi8EE3getEi"));
    }
    CHECK(concrete == 14);
    cxx_free(m);
}

static void check_invalid(void) {
    char out[16] = "old";
    CHECK(!cxx_mangle(NULL, CXX_COMPLETE, out, sizeof(out)) && !out[0]);
    CHECK(!cxx_parse(NULL, 1));
    CHECK(!cxx_import_file("tests/no-such-interop-header.hpp"));
    cxx_free(NULL);
    const char *bad[] = {
        "class", "namespace n { struct X { int x[;", "template <typename T",
        "void broken(int, const char *", "/* unfinished", "enum class Incomplete :",
        "struct Loop { Loop field; };", "struct A : B {}; struct B : A {};"
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CxxModule *m = cxx_parse(bad[i], strlen(bad[i]));
        if (m) {
            const CxxRecord *loop = cxx_find_record(m, "Loop");
            CHECK(!loop || !loop->layout_known);
        }
        cxx_free(m);
    }
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "--source")) {
        fputs(declarations, stdout);
        fputs(definitions, stdout);
        fputs(layout_source, stdout);
        fputs(templates, stdout);
        /* The alias alone requires the class layout, but not its method body. */
        fputs("template struct math::linear::Pack<unsigned short,8>;\n", stdout);
        fputs("static_assert(sizeof(kit::Block) == 32 && alignof(kit::Block) == 8);\n"
              "static_assert(sizeof(kit::Item) == 12 && sizeof(kit::Triple) == 24);\n"
              "static_assert(sizeof(kit::Base) == 16 && sizeof(kit::Derived) == 16);\n", stdout);
        return ferror(stdout) ? 1 : 0;
    }
    bool print = argc == 2 && !strcmp(argv[1], "--symbols");
    if (argc != 1 && !print) return 2;
    CxxModule *m = cxx_parse(declarations, sizeof(declarations) - 1);
    CHECK(m);
    if (m) {
        check_symbols(m, print);
        if (!print) check_declarations(m);
        cxx_free(m);
    }
    check_templates(print);
    if (print) return failures ? 1 : 0;
    check_layouts();
    check_invalid();
    printf("%u checks, %u failures\n", checks, failures);
    return failures ? 1 : 0;
}
