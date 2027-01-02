import Foundation

func idOpt(_ opt: URL?, _ extra: URL, _ extra2: URL) -> URL? {
    let fn = {
        _ = extra
        _ = extra2
        return opt.map { $0 }
    }
    return fn()
}

let u1 = URL(fileURLWithPath: "/tmp/a/dir")
let u2 = URL(fileURLWithPath: "/tmp/a/dir/file.swift")
print(idOpt(u1, u2, u1)?.path ?? "NIL")
