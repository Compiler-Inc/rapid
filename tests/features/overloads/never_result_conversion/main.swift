func begin(_ arg: String? = nil) async -> Int32 { 24 }
func begin(_ arg: String? = nil) async -> Never {
    let code: Int32 = await begin(arg)
    fatalError("result \(code)")
}
let result: Int32 = await begin()
print(result)
