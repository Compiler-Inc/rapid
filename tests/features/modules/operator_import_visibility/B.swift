import CryptoKit
import Foundation

func digestMatches<H: HashFunction>(_ hf: H.Type, _ data: Data) -> String {
    var h = hf.init()
    h.update(data: data)
    let r = h.finalize()
    let sameData = r == Data(r)
    let sameEmpty = r == DispatchData.empty
    return "\(sameData) \(sameEmpty)"
}
