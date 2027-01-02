import Foundation

func idOpt(_ opt: URL?) -> URL? {
    let fn = { opt.map { $0 } }
    return fn()
}

let u = URL(fileURLWithPath: "/tmp/a/dir")
print(idOpt(u)?.path ?? "NIL")
