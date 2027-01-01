/* Link with swiftui_{gen,lower}.c and compiler/{arena,ast,lexer,parser}.c.
 * --emit DIR writes a simulator object and two standalone Swift clients.
 * Emit only the Native declaration module from Surface.swift. Each client
 * links against Native.o so all concrete definitions come from this emitter. */
#define _DARWIN_C_SOURCE
#include "../swiftui/swiftui_gen.h"
#include "../swiftui/swiftui_lower.h"
#include "../compiler/parser.h"
#include <unistd.h>

#define CHECK(c) do { if (!(c)) { \
    fprintf(stderr, "representable test, line %d: %s\n", __LINE__, #c); \
    exit(1); \
} } while (0)

static const char *const surface[] = {
    "import SwiftUI\n",
    "import UIKit\n",
    "\n",
    "public struct Panel: UIViewRepresentable {\n",
    "    public init() {}\n",
    "    public func makeUIView(context: Context) -> UIView { UIView(frame: .zero) }\n",
    "    public func updateUIView(_ uiView: UIView, context: Context) {}\n",
    "}\n",
    "\n",
    "public struct Screen: UIViewControllerRepresentable {\n",
    "    public init() {}\n",
    "    public func makeUIViewController(context: Context) -> UIViewController { UIViewController() }\n",
    "    public func updateUIViewController(_ uiViewController: UIViewController, context: Context) {}\n",
    "}\n",
    "\n",
    "public struct Level: EnvironmentKey {\n",
    "    public static let defaultValue: Int = 7\n",
    "}\n",
    "\n",
    "public struct Enabled: EnvironmentKey {\n",
    "    public static let defaultValue: Bool = true\n",
    "}\n",
    "\n",
    "public struct Quiet: EnvironmentKey {\n",
    "    public static var defaultValue: Bool { false }\n",
    "}\n",
    "\n",
    "public struct Total: PreferenceKey {\n",
    "    public static var defaultValue: Int { 3 }\n",
    "    public static func reduce(value: inout Int, nextValue: () -> Int) { value += nextValue() }\n",
    "}\n",
    "\n",
    "public struct Identity: ViewModifier {\n",
    "    public init() {}\n",
    "    public func body(content: Content) -> some View { content }\n",
    "}\n",
    "\n",
    "public struct Relay<T>: ViewModifier {\n",
    "    public init() {}\n",
    "    public func body(content: Content) -> some View { content }\n",
    "}\n",
    "\n",
    "@frozen public struct SwitchBox: View {\n",
    "    @Binding public var flag: Bool\n",
    "    public init(flag: Binding<Bool>) { _flag = flag }\n",
    "    public var body: some View { Text(\"Flag\") }\n",
    "}\n",
    "\n",
    "@frozen public struct CountBox: View {\n",
    "    @Binding public var count: Int\n",
    "    public init(count: Binding<Int>) { _count = count }\n",
    "    public var body: some View { Text(\"Count\") }\n",
    "}\n",
    "\n",
    "@frozen public struct Forward: View {\n",
    "    @Binding public var flag: Bool\n",
    "    public init(flag: Binding<Bool>) { _flag = flag }\n",
    "    public var body: some View { SwitchBox(flag: $flag) }\n",
    "}\n",
    NULL
};

static const char *const client[] = {
    "import SwiftUI\n",
    "import UIKit\n",
    "import Native\n",
    "\n",
    "@inline(never) func erased(_ value: Any) -> Any { value }\n",
    "\n",
    "@MainActor @inline(never) func checkBody<V: View>(_ view: V, _ body: Any.Type) {\n",
    "    precondition(ObjectIdentifier(V.Body.self) == ObjectIdentifier(body))\n",
    "    let copy = erased(view) as! V\n",
    "    withExtendedLifetime(AnyView(copy)) {}\n",
    "}\n",
    "\n",
    "@MainActor @inline(never) func checkPanel<V: UIViewRepresentable>(_ view: V) {\n",
    "    checkBody(view, Never.self)\n",
    "    precondition(ObjectIdentifier(V.UIViewType.self) == ObjectIdentifier(UIView.self))\n",
    "    precondition(ObjectIdentifier(V.Coordinator.self) == ObjectIdentifier(Void.self))\n",
    "    withExtendedLifetime(view.makeCoordinator()) {}\n",
    "}\n",
    "\n",
    "@MainActor @inline(never) func checkScreen<V: UIViewControllerRepresentable>(_ view: V) {\n",
    "    checkBody(view, Never.self)\n",
    "    precondition(ObjectIdentifier(V.UIViewControllerType.self) == ObjectIdentifier(UIViewController.self))\n",
    "    precondition(ObjectIdentifier(V.Coordinator.self) == ObjectIdentifier(Void.self))\n",
    "    withExtendedLifetime(view.makeCoordinator()) {}\n",
    "}\n",
    "\n",
    "@inline(never) func checkEnvironment<K: EnvironmentKey>(_ key: K.Type) where K.Value == Int {\n",
    "    var values = EnvironmentValues()\n",
    "    precondition(K.defaultValue == 7 && values[key] == 7)\n",
    "    precondition(K._valuesEqual(7, 7) && !K._valuesEqual(7, 8))\n",
    "    values[key] = 31\n",
    "    var copy = values\n",
    "    copy[key] = -2\n",
    "    precondition(values[key] == 31 && copy[key] == -2)\n",
    "    precondition(EnvironmentValues()[key] == 7)\n",
    "}\n",
    "\n",
    "@inline(never) func checkToggle<K: EnvironmentKey>(_ key: K.Type, initial: Bool) where K.Value == Bool {\n",
    "    precondition(MemoryLayout<K.Value>.size == 1 && K.defaultValue == initial)\n",
    "    var values = EnvironmentValues()\n",
    "    precondition(values[key] == initial)\n",
    "    values[key] = !initial\n",
    "    precondition(values[key] != initial && EnvironmentValues()[key] == initial)\n",
    "    precondition(K._valuesEqual(initial, initial) && !K._valuesEqual(initial, !initial))\n",
    "}\n",
    "\n",
    "@inline(never) func checkReduction<K: PreferenceKey>(_ key: K.Type) where K.Value == Int {\n",
    "    var value = K.defaultValue\n",
    "    precondition(value == 3)\n",
    "    var calls = 0\n",
    "    for n in [20, -3, 22] {\n",
    "        K.reduce(value: &value) {\n",
    "            calls += 1\n",
    "            return n\n",
    "        }\n",
    "    }\n",
    "    precondition(calls == 3 && value == 42)\n",
    "}\n",
    "\n",
    "@MainActor @inline(never) func checkModifier<M: ViewModifier>(_ modifier: M) {\n",
    "    precondition(ObjectIdentifier(M.Body.self) == ObjectIdentifier(M.Content.self))\n",
    "    withExtendedLifetime(AnyView(Text(\"Probe\").modifier(modifier))) {}\n",
    "}\n",
    "\n",
    "@MainActor final class Model {\n",
    "    var flag = false\n",
    "    var count = -17\n",
    "    var writes = 0\n",
    "    var disabled = false\n",
    "}\n",
    "\n",
    "@MainActor @inline(never) func checkBindings(_ model: Model) {\n",
    "    let flag = Binding(get: { model.flag }, set: { model.flag = $0; model.writes += 1 })\n",
    "    let count = Binding(get: { model.count }, set: { model.count = $0; model.writes += 1 })\n",
    "    let first = SwitchBox(flag: flag)\n",
    "    let second = CountBox(count: count)\n",
    "    checkBody(first, Text.self)\n",
    "    checkBody(second, Text.self)\n",
    "    precondition(erased(first.body) is Text && erased(second.body) is Text)\n",
    "    precondition(!first.flag && second.count == -17)\n",
    "    let flagAlias = (erased(first) as! SwitchBox).$flag\n",
    "    let countAlias = (erased(second) as! CountBox).$count\n",
    "    first.flag = true\n",
    "    second.count = 0x1_0000_0007\n",
    "    precondition(model.flag && flagAlias.wrappedValue && model.count == 0x1_0000_0007)\n",
    "    precondition(countAlias.wrappedValue == model.count)\n",
    "    flagAlias.wrappedValue = false\n",
    "    countAlias.wrappedValue = -0x1_0000_0009\n",
    "    precondition(!model.flag && !first.flag && second.count == -0x1_0000_0009)\n",
    "    precondition(model.writes == 4)\n",
    "    model.flag = true\n",
    "    model.count = 47\n",
    "    precondition(first.$flag.wrappedValue && second.$count.wrappedValue == 47)\n",
    "}\n",
    "\n",
    "@MainActor final class Observer {\n",
    "    weak var owner: Model?\n",
    "}\n",
    "\n",
    "@MainActor @inline(never) func forwarded(_ observer: Observer) -> Binding<Bool> {\n",
    "    let model = Model()\n",
    "    observer.owner = model\n",
    "    var transaction = Transaction()\n",
    "    transaction.disablesAnimations = true\n",
    "    let original = Binding(get: { model.flag }, set: { value, transaction in\n",
    "        model.flag = value\n",
    "        model.disabled = transaction.disablesAnimations\n",
    "        model.writes += 1\n",
    "    }).transaction(transaction)\n",
    "    let parent = Forward(flag: original)\n",
    "    checkBody(parent, SwitchBox.self)\n",
    "    let child = erased(parent.body) as! SwitchBox\n",
    "    child.flag = true\n",
    "    precondition(model.flag && model.disabled && model.writes == 1)\n",
    "    model.flag = false\n",
    "    model.disabled = false\n",
    "    precondition(!child.flag)\n",
    "    return child.$flag\n",
    "}\n",
    "\n",
    "@MainActor @inline(never) func exerciseProjection(_ observer: Observer) {\n",
    "    let projection = forwarded(observer)\n",
    "    precondition(observer.owner != nil && !projection.wrappedValue)\n",
    "    projection.wrappedValue = true\n",
    "    precondition(observer.owner?.flag == true && observer.owner?.writes == 2)\n",
    "    precondition(observer.owner?.disabled == true)\n",
    "}\n",
    "\n",
    "@main struct Client {\n",
    "    @MainActor static func main() {\n",
    "        precondition(erased(Panel.self) is any UIViewRepresentable.Type)\n",
    "        precondition(erased(Screen.self) is any UIViewControllerRepresentable.Type)\n",
    "        precondition(!(erased(Screen.self) is any UIViewRepresentable.Type))\n",
    "        checkPanel(Panel())\n",
    "        checkScreen(Screen())\n",
    "        precondition(erased(Level.self) is any EnvironmentKey.Type)\n",
    "        precondition(erased(Total.self) is any PreferenceKey.Type)\n",
    "        precondition(Level.defaultValue == 7 && Enabled.defaultValue && !Quiet.defaultValue)\n",
    "        checkEnvironment(Level.self)\n",
    "        checkToggle(Enabled.self, initial: true)\n",
    "        checkToggle(Quiet.self, initial: false)\n",
    "        checkReduction(Total.self)\n",
    "        checkModifier(Identity())\n",
    "        checkModifier(Relay<Int>())\n",
    "        checkModifier(Relay<String>())\n",
    "        checkBindings(Model())\n",
    "        let observer = Observer()\n",
    "        exerciseProjection(observer)\n",
    "        precondition(observer.owner == nil)\n",
    "        print(\"REPRESENTABLE_OK\")\n",
    "    }\n",
    "}\n",
    NULL
};

static const char *const live[] = {
    "import SwiftUI\n",
    "import UIKit\n",
    "import Native\n",
    "\n",
    "@MainActor func platformView(_ root: UIView, _ size: CGSize, controller: Bool) -> UIView? {\n",
    "    if root.bounds.size == size {\n",
    "        if controller, let owner = root.next as? UIViewController,\n",
    "           type(of: owner) == UIViewController.self { return root }\n",
    "        if !controller && type(of: root) == UIView.self { return root }\n",
    "    }\n",
    "    for child in root.subviews {\n",
    "        if let match = platformView(child, size, controller: controller) { return match }\n",
    "    }\n",
    "    return nil\n",
    "}\n",
    "\n",
    "@MainActor func poll(_ predicate: () -> Bool) async -> Bool {\n",
    "    for _ in 0..<60 {\n",
    "        if predicate() { return true }\n",
    "        try? await Task.sleep(for: .milliseconds(15))\n",
    "    }\n",
    "    return predicate()\n",
    "}\n",
    "\n",
    "struct LiveContent: View {\n",
    "    @State private var mounted = true\n",
    "    @State private var flag = false\n",
    "    @State private var count = 113\n",
    "    @State private var status = \"Mounting\"\n",
    "\n",
    "    var body: some View {\n",
    "        VStack {\n",
    "            if mounted {\n",
    "                Panel().frame(width: flag ? 141 : 121, height: 41)\n",
    "                Screen().frame(width: CGFloat(count), height: 53)\n",
    "            }\n",
    "            Forward(flag: $flag).modifier(Identity())\n",
    "            CountBox(count: $count).modifier(Relay<Int>())\n",
    "            Text(status)\n",
    "        }.task {\n",
    "            let result = await inspect()\n",
    "            status = result\n",
    "            FileHandle.standardOutput.write(Data((result + \"\\n\").utf8))\n",
    "            let output = URL.documentsDirectory.appending(path: \"representable-result.txt\")\n",
    "            try? result.write(to: output, atomically: true, encoding: .utf8)\n",
    "        }\n",
    "    }\n",
    "\n",
    "    @MainActor private func inspect() async -> String {\n",
    "        let values = EnvironmentValues()\n",
    "        guard values[Level.self] == 7 && values[Enabled.self] && !values[Quiet.self] else {\n",
    "            return \"ENVIRONMENT_FAILED\"\n",
    "        }\n",
    "        var panel: UIView?\n",
    "        var screen: UIView?\n",
    "        let appeared = await poll {\n",
    "            let windows = UIApplication.shared.connectedScenes.compactMap { $0 as? UIWindowScene }\n",
    "                .flatMap { $0.windows }\n",
    "            for window in windows where window.isKeyWindow {\n",
    "                panel = platformView(window, CGSize(width: 121, height: 41), controller: false)\n",
    "                screen = platformView(window, CGSize(width: 113, height: 53), controller: true)\n",
    "                if panel != nil && screen != nil { return true }\n",
    "            }\n",
    "            return false\n",
    "        }\n",
    "        guard appeared, let panel, let screen else {\n",
    "            return panel == nil ? \"PANEL_MISSING\" : \"SCREEN_MISSING\"\n",
    "        }\n",
    "        SwitchBox(flag: $flag).$flag.wrappedValue = true\n",
    "        CountBox(count: $count).count = 151\n",
    "        let updated = await poll {\n",
    "            panel.bounds.width == 141 && screen.bounds.width == 151\n",
    "        }\n",
    "        guard updated else { return \"RESIZE_FAILED\" }\n",
    "        mounted = false\n",
    "        let removed = await poll { panel.window == nil && screen.window == nil }\n",
    "        return removed ? \"REPRESENTABLE_LIVE_OK\" : \"DETACH_FAILED\"\n",
    "    }\n",
    "}\n",
    "\n",
    "@main struct Live: App {\n",
    "    var body: some Scene { WindowGroup { LiveContent() } }\n",
    "}\n",
    NULL
};

static void write_source(const char *path, const char *const *source) {
    FILE *f = fopen(path, "wb");
    CHECK(f);
    while (*source) CHECK(fputs(*source++, f) >= 0);
    CHECK(!fclose(f));
}

static bool has_option(const MeBuilder *m, const char *flag, const char *value) {
    for (size_t i = 0; i < m->noptions; ++i) {
        const struct linker_option_command *option = m->options[i];
        const char *first = (const char *)(option + 1);
        if (option->cmd == LC_LINKER_OPTION && option->count == (value ? 2u : 1u) &&
            !strcmp(first, flag) && (!value || !strcmp(first + strlen(first) + 1, value))) return true;
    }
    return false;
}

static void inspect(MeBuilder *m) {
    CHECK(has_option(m, "-lobjc", NULL));
    CHECK(has_option(m, "-framework", "SwiftUI"));
    CHECK(has_option(m, "-framework", "UIKit"));
    static const char *const definitions[] = {
        "_$s6Native5PanelVACycfC",
        "_$s6Native5PanelV10makeUIView7contextSo0D0C7SwiftUI0D20RepresentableContextVyACG_tF",
        "_$s6Native5PanelV12updateUIView_7contextySo0D0C_7SwiftUI0D20RepresentableContextVyACGtF",
        "_$s6Native5PanelV7SwiftUI19UIViewRepresentableAAMc",
        "_$s6Native5PanelV7SwiftUI4ViewAAMc",
        "_$s6Native6ScreenVACycfC",
        "_$s6Native6ScreenV20makeUIViewController7contextSo0dE0C7SwiftUI0dE20RepresentableContextVyACG_tF",
        "_$s6Native6ScreenV22updateUIViewController_7contextySo0dE0C_7SwiftUI0dE20RepresentableContextVyACGtF",
        "_$s6Native6ScreenV7SwiftUI29UIViewControllerRepresentableAAMc",
        "_$s6Native6ScreenV7SwiftUI4ViewAAMc",
        "_$s6Native5LevelV7SwiftUI14EnvironmentKeyAAMc",
        "_$s6Native7EnabledV7SwiftUI14EnvironmentKeyAAMc",
        "_$s6Native5QuietV7SwiftUI14EnvironmentKeyAAMc",
        "_$s6Native7EnabledV12defaultValueSbvgZ",
        "_$s6Native5QuietV12defaultValueSbvgZ",
        "_$s6Native5TotalV7SwiftUI13PreferenceKeyAAMc",
        "_$s6Native8IdentityV7SwiftUI12ViewModifierAAMc",
        "_$s6Native5RelayVyxG7SwiftUI12ViewModifierAAMc",
        "_$s6Native7ForwardV4bodyQrvg",
        "_$s6Native9SwitchBoxV5$flag7SwiftUI7BindingVySbGvg",
        "_$s6Native8CountBoxV6$count7SwiftUI7BindingVySiGvg"
    };
    static const char *const requirements[] = {
        "_$s7SwiftUI7BindingV12wrappedValuexvg",
        "_$s7SwiftUI7BindingV12wrappedValuexvs",
        "_$s7SwiftUI7BindingV14projectedValueACyxGvg",
        "_$s7SwiftUI19UIViewRepresentableMp",
        "_$s7SwiftUI29UIViewControllerRepresentableMp",
        "_$s7SwiftUI19UIViewRepresentablePAA4ViewTb",
        "_$s7SwiftUI29UIViewControllerRepresentablePAA4ViewTb",
        "_$s10UIViewType7SwiftUI0A13RepresentablePTl",
        "_$s20UIViewControllerType7SwiftUI0aB13RepresentablePTl",
        "_$s11Coordinator7SwiftUI19UIViewRepresentablePTl",
        "_$s11Coordinator7SwiftUI29UIViewControllerRepresentablePTl",
        "_$s5Value7SwiftUI14EnvironmentKeyPTl",
        "_$s7SwiftUI14EnvironmentKeyP12defaultValue0F0QzvgZTq",
        "_$s7SwiftUI14EnvironmentKeyP12_valuesEqualySb5ValueQz_AFtFZTq",
        "_$s7SwiftUI13PreferenceKeyP6reduce5value9nextValuey0H0Qzz_AHyXEtFZTq",
        "_$s7SwiftUI12ViewModifierP4body7content4BodyQzAA01_cD8_ContentVyxG_tFTq"
    };
    for (size_t i = 0; i < sizeof(definitions) / sizeof(*definitions); ++i) {
        int idx = me_find_sym(m, definitions[i]);
        if (idx < 0 || m->syms[idx].sec_idx < 0 || !m->syms[idx].is_ext) {
            fprintf(stderr, "missing definition %s\n", definitions[i]);
            exit(1);
        }
    }
    for (size_t i = 0; i < sizeof(requirements) / sizeof(*requirements); ++i) {
        int idx = me_find_sym(m, requirements[i]);
        if (idx < 0 || m->syms[idx].sec_idx != -1) {
            fprintf(stderr, "missing runtime reference %s\n", requirements[i]);
            exit(1);
        }
    }
}

static void reject_invalid(const SgOptions *opts) {
    static const char *const malformed[] = {
        "struct Bad: EnvironmentKey { static let defaultValue: Bool = 7 }",
        "struct Bad: EnvironmentKey { typealias Value = Int; static var defaultValue: Bool { true } }",
        "struct Bad: UIViewRepresentable { func makeUIView(context: Context) -> UIView { UIView(frame: .zero) } }",
        "struct Bad: View { @Binding var flag: Bool; var body: some View { SwitchBox(flag: flag) } }",
        "struct Bad: View { @Binding var count: Int; var body: some View { SwitchBox(flag: $count) } }",
        "struct Bad: View { var flag: Bool; var body: some View { SwitchBox(flag: $flag) } }"
    };
    const char *files[] = {"Malformed.swift", "Surface.swift"};
    for (size_t i = 0; i < sizeof(malformed) / sizeof(*malformed); i++) {
        write_source(files[0], (const char *const[]){malformed[i], NULL});
        MeBuilder m;
        char err[512] = {0};
        CHECK(!sg_compile_module_to_builder(files, 2, &m, opts, NULL, err, sizeof(err)));
        CHECK(*err);
    }
    CHECK(!unlink(files[0]));
}

static SuIrModule *lower(const char *const *lines) {
    size_t count = 0;
    for (size_t i = 0; lines[i]; i++) count += strlen(lines[i]);
    char *text = calloc(count + 1, 1);
    CHECK(text != NULL && count <= UINT32_MAX);
    for (size_t i = 0, offset = 0; lines[i]; i++) {
        size_t n = strlen(lines[i]);
        memcpy(text + offset, lines[i], n);
        offset += n;
    }
    Arena arena;
    arena_init(&arena, 4096);
    ParseResult result = {0};
    SourceFile *file = parse_source_file(&arena, text, (uint32_t)count, &result);
    CHECK(file && result.ok);
    SuIrLowerOptions opts = su_ir_default_options("Native");
    opts.validate_after_lower = true;
    char err[512] = {0};
    SuIrModule *mod = su_ir_lower_source_file(file, &opts, err, sizeof(err));
    CHECK(mod);
    arena_free(&arena);
    free(text);
    return mod;
}

static void check_ir(void) {
    SuIrModule *mod = lower(surface);
    if (mod->has_errors)
        for (size_t i = 0; i < mod->diag_count; i++) fprintf(stderr, "%s\n", mod->diags[i].message);
    CHECK(!mod->has_errors && mod->view_count == 11);
    const SuIrView *v = su_ir_find_view(mod, "Screen");
    CHECK(v && v->kind == SU_IR_DECL_UI_CONTROLLER_REPRESENTABLE && !v->body);
    CHECK(v->conformance.has_make && v->conformance.has_update);
    CHECK(!strcmp(v->conformance.associated_type, "UIViewController"));
    CHECK(!strcmp(v->conformance.coordinator_type, "Void"));
    v = su_ir_find_view(mod, "Panel");
    CHECK(v && v->kind == SU_IR_DECL_UI_VIEW_REPRESENTABLE && !v->body);
    CHECK(v->conformance.has_make && v->conformance.has_update);
    v = su_ir_find_view(mod, "Quiet");
    CHECK(v && v->kind == SU_IR_DECL_ENVIRONMENT_KEY && !v->prop_count);
    CHECK(!strcmp(v->conformance.associated_type, "Bool"));
    CHECK(!strcmp(v->conformance.default_expr, "false"));
    v = su_ir_find_view(mod, "Total");
    CHECK(v && v->kind == SU_IR_DECL_PREFERENCE_KEY && v->conformance.has_reduce);
    CHECK(!strcmp(v->conformance.default_expr, "3"));
    v = su_ir_find_view(mod, "Forward");
    const SuIrProp *p = su_ir_find_prop(v, "flag");
    CHECK(p && p->kind == SU_IR_PROP_BINDING && !strcmp(p->storage_name, "_flag"));
    char *dump = su_ir_dump_module(mod);
    CHECK(dump && strstr(dump, "makeUIView(context:)") && strstr(dump, "updateUIViewController(_:context:)"));
    CHECK(strstr(dump, "reduce(value:nextValue:)") && strstr(dump, "defaultValue = 7") && strstr(dump, "$flag"));
    free(dump);
    su_ir_module_free(mod);

    mod = lower((const char *const[]){
        "struct Custom: UIViewRepresentable {\n"
        "    typealias Coordinator = Int\n"
        "    func makeCoordinator() -> Int { 42 }\n"
        "    func makeUIView(context: Context) -> UILabel { UILabel() }\n"
        "    func updateUIView(_ view: UILabel, context: Context) {}\n"
        "    static func dismantleUIView(_ view: UILabel, coordinator: Int) {}\n"
        "    func sizeThatFits(_ proposal: ProposedViewSize, uiView: UILabel, context: Context) -> CGSize? { nil }\n"
        "}\n", NULL});
    v = su_ir_find_view(mod, "Custom");
    CHECK(!mod->has_errors && v && v->conformance.has_make_coordinator);
    CHECK(!strcmp(v->conformance.coordinator_type, "Int") && !strcmp(v->conformance.associated_type, "UILabel"));
    CHECK(v->conformance.has_size_that_fits && v->conformance.has_dismantle);
    su_ir_module_free(mod);

    mod = lower((const char *const[]){
        "struct BadKey: EnvironmentKey { let defaultValue = true }\n"
        "struct BadPref: PreferenceKey { static let defaultValue = 1 }\n"
        "struct BadView: UIViewRepresentable { func makeUIView(context: Context) -> UIView { UIView() } }\n",
        NULL});
    CHECK(mod->has_errors && mod->diag_count == 3);
    CHECK(strstr(mod->diags[0].message, "defaultValue") && strstr(mod->diags[1].message, "reduce"));
    CHECK(strstr(mod->diags[2].message, "updateUIView"));
    su_ir_module_free(mod);
}

static void generate(void) {
    check_ir();
    write_source("Surface.swift", surface);
    write_source("Client.swift", client);
    write_source("Live.swift", live);
    const char *inputs[] = {"Surface.swift"};
    SgOptions opts = {.module_name = "Native", .minos_ver = sg_ver(27, 3, 0),
                      .sdk_ver = sg_ver(27, 3, 0), .emit_views = true};
    reject_invalid(&opts);
    MeBuilder m;
    char err[512] = {0};
    if (!sg_compile_module_to_builder(inputs, 1, &m, &opts, NULL, err, sizeof(err))) {
        fprintf(stderr, "cannot emit Native: %s\n", err);
        exit(1);
    }
    CHECK(me_ok(&m));
    inspect(&m);
    size_t count = m.nsyms;
    CHECK(!sg_emit_representable(&m, "Native", "Panel", false));
    CHECK(!sg_emit_representable_conformance(&m, &(SgRepresentableConformance){0}));
    CHECK(!sg_emit_environment_key_conformance(&m, &(SgEnvironmentKeyConformance){0}));
    CHECK(m.nsyms == count && me_ok(&m));
    CHECK(me_write_obj_plat(&m, "Native.o", PLATFORM_IOSSIMULATOR, opts.minos_ver, opts.sdk_ver));
    me_free(&m);
}

int main(int argc, char **argv) {
    if (argc == 3 && !strcmp(argv[1], "--emit")) {
        CHECK(!chdir(argv[2]));
        generate();
        return 0;
    }
    CHECK(argc == 1);
    char dir[] = "/tmp/representable.XXXXXXXX";
    CHECK(mkdtemp(dir) && !chdir(dir));
    generate();
    CHECK(!unlink("Surface.swift") && !unlink("Native.o"));
    CHECK(!unlink("Client.swift") && !unlink("Live.swift"));
    CHECK(!chdir("/") && !rmdir(dir));
    return 0;
}
