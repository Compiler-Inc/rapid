struct InitUnique: ~Copyable {}
struct Holder { init(_ x: InitUnique) {} }
