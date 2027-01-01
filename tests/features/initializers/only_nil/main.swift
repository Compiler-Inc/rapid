import Foundation

func nothing() throws {
    print(Never1("a")?.a ?? 0, Never1(both: true)?.a ?? 0, Plain(n: 3) === nil, Way(1) == nil)
    print(Derived(extra: 4).name, Derived(extra: 5).extra, Base().name)
    let archiver = NSKeyedArchiver(requiringSecureCoding: false)
    archiver.finishEncoding()
    let reader = try NSKeyedUnarchiver(forReadingFrom: archiver.encodedData)
    reader.requiresSecureCoding = false
    print(Base(coder: reader) == nil, Derived(coder: reader) == nil)
}

do { try nothing() } catch { print("failed") }
