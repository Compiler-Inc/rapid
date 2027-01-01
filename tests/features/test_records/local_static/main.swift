func run() -> Int32 {
    enum Local {
        @section("__DATA,__slots") @used static let code: Int32 = 42
    }
    return Local.code
}
print(run())
