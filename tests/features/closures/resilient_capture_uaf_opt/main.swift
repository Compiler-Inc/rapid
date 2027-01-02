import Foundation

func fDate(_ a: Date) -> Double {
    let c = { a.timeIntervalSince1970 }
    return c()
}

func fUUID(_ a: UUID) -> String {
    let c = { a.uuidString }
    return c()
}

func fURL(_ a: URL) -> String {
    let c = { a.path }
    return c()
}

let d = Date(timeIntervalSince1970: 123456)
let id = UUID(uuidString: "12345678-1234-1234-1234-123456789ABC")!
let u = URL(fileURLWithPath: "/tmp/foo/bar")
print(fDate(d), fUUID(id), fURL(u))
