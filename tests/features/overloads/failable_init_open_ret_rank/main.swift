import Foundation

let text = "hello"
let out: String = text.withCString { ptr in
    let opt: UnsafePointer<CChar>? = ptr
    return opt.map(String.init) ?? ""
}
print(out)
