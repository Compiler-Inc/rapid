protocol LayerItem {
    var tag: String { get }
}

protocol SceneItem {
    var label: String { get }
}

struct EitherLayer<A: LayerItem, B: LayerItem>: LayerItem {
    let tag: String
}

struct EitherScene<A: SceneItem, B: SceneItem>: SceneItem {
    let label: String
}

struct PinItem: LayerItem {
    let tag: String
    init(_ name: String, weight: Int = 1) {
        self.tag = "pin:\(name):\(weight)"
    }
}

struct BadgeItem: LayerItem {
    let tag: String
    init(_ name: String, scale: Int = 2) {
        self.tag = "badge:\(name):\(scale)"
    }
}

@resultBuilder
struct LayerBuilder {
    static func buildBlock<T: LayerItem>(_ value: T) -> T { value }
    static func buildEither<A: LayerItem, B: LayerItem>(first: A) -> EitherLayer<A, B> {
        EitherLayer(tag: first.tag)
    }
    static func buildEither<A: LayerItem, B: LayerItem>(second: B) -> EitherLayer<A, B> {
        EitherLayer(tag: second.tag)
    }
}

@resultBuilder
struct SceneBuilder {
    static func buildBlock<T: SceneItem>(_ value: T) -> T { value }
    static func buildEither<A: SceneItem, B: SceneItem>(first: A) -> EitherScene<A, B> {
        EitherScene(label: first.label)
    }
    static func buildEither<A: SceneItem, B: SceneItem>(second: B) -> EitherScene<A, B> {
        EitherScene(label: second.label)
    }
}

struct Entry {
    let name: String
    let isPin: Bool
}

struct RepeatGroup<Content> {
    let content: Content
}

extension RepeatGroup where Content: SceneItem {
    init(_ items: [Entry], @SceneBuilder content: (Entry) -> Content) {
        self.content = content(items[0])
    }
}

extension RepeatGroup where Content: LayerItem {
    init(_ items: [Entry], @LayerBuilder content: (Entry) -> Content) {
        self.content = content(items[0])
    }
}

extension RepeatGroup: LayerItem where Content: LayerItem {
    var tag: String { content.tag }
}

func renderLayer<C: LayerItem>(@LayerBuilder _ build: () -> C) -> String {
    build().tag
}

func pickClosure() -> (Int) -> String {
    { "sync:\($0)" }
}

func pickClosure() -> (Int) async -> String {
    { n in "async:\(n)" }
}

func pickThrowingClosure() -> (Int) throws -> String {
    { "sync_throws:\($0)" }
}

func pickThrowingClosure() -> (Int) async throws -> String {
    { n in "async_throws:\(n)" }
}

func makeAsync() -> (Int) async -> String {
    pickClosure()
}

func makeAsyncThrowing() -> (Int) async throws -> String {
    pickThrowingClosure()
}

let entries = [Entry(name: "a", isPin: true)]
let rendered = renderLayer {
    RepeatGroup(entries) { entry in
        if entry.isPin {
            PinItem(entry.name)
        } else {
            BadgeItem(entry.name)
        }
    }
}
print(rendered)

let f1: (Int) async -> String = makeAsync()
let f2: (Int) async throws -> String = makeAsyncThrowing()
print(type(of: f1) == ((Int) async -> String).self)
print(type(of: f2) == ((Int) async throws -> String).self)
