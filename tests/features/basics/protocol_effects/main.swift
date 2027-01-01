struct Lengths: Loading {
    func load(_ key: String) async throws -> Int { return key.count }
    func size() async -> Int { return 3 }
    func check(_ value: Int) throws { print("checked", value) }
    var label: String { return "lengths" }
    static func standard() throws -> Int { return 9 }
}

let loading: any Loading = Lengths()
print(try await loading.load("abc"), await loading.size(), loading.label)
try loading.check(4)
print(try type(of: loading).standard())
