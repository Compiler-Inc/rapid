import ModBase

extension String: ModBase.Marker {}

public func greet(_ name: String) -> String {
    "hi \(name)"
}
