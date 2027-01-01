protocol Editable {
    associatedtype Value
    var content: Value { get set }
}

struct Filter: Editable {
    var content: ((Int) -> Int)?
}

enum Stop: Error { case here }

func update<E: Editable>(_ editor: inout E, _ action: (inout E.Value) throws -> Void) {
    do {
        try action(&editor.content)
    } catch {
        print("caught")
    }
}
