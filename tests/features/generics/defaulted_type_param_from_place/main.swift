protocol Marker { var code: Int { get } }
struct Concrete: Marker { let code: Int }
struct Registry {
    private func store<T>(_ value: Marker, as: T.Type = T.self) -> T {
        value as! T
    }
    func fetch() -> Marker {
        return self.store(Concrete(code: 9))
    }
}
print(Registry().fetch().code)
