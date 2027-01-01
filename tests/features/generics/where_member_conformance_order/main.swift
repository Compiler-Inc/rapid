protocol OptBox {
    associatedtype Wrapped
    var wrapped: Wrapped? { get }
}

extension Optional: OptBox {
    var wrapped: Wrapped? { self }
}

protocol Holder {
    associatedtype Value
    var value: Value { get }
}

struct StrHolder: Holder {
    let value: String?
}

func unwrap<H: Holder>(_ h: H) -> String
    where H.Value: OptBox, H.Value.Wrapped == String
{
    h.value.wrapped ?? "empty"
}

print(unwrap(StrHolder(value: "ok")))
print(unwrap(StrHolder(value: nil)))
