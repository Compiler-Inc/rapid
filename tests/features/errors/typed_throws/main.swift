print(explain("5023"), explain(""), explain("12x4"), separator: ", ")
print(failure("1", "20") == nil, failure("1", "") == .empty, failure("v1", "") == .bad("v", position: 0))
if let version = try? Version("15", "4") {
    print(version.major, version.minor)
}
do {
    print(try erased("41"))
    print(try erased("4-1"))
} catch {
    print("erased \(error is DigitError)")
}
print((try? sum("30", "12")) ?? -1, (try? sum("30", "q")) ?? -1)
