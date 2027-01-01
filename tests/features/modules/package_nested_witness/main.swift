import Names

extension Container.Kind: CustomStringConvertible {
    package var description: String { "content" }
}

func describe<T: CustomStringConvertible>(_ x: T) -> String { x.description }
print(describe(Container.Kind.content))
