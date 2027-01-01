/// An unspecialized generic metatype argument such as `Box.self` infers its
/// generic arguments from the enclosing call and contextual type.
final class Box<Element> {
    var value: Element
    init(_ value: Element) { self.value = value }
}

struct Wrap<Element> {
    struct Inner {
        var box: Box<Element>
        init(_ box: Box<Element>) { self.box = box }
    }

    var inner: Inner

    init(_ raw: AnyObject) {
        self.inner = Wrap<Element>.Inner(unsafeDowncast(raw, to: Box.self))
    }

    init(explicit raw: AnyObject) {
        self.inner = Wrap<Element>.Inner(unsafeDowncast(raw, to: Box<Element>.self))
    }
}
