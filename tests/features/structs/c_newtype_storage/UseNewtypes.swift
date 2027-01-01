import CoreGraphics
import FileProvider
import Foundation

func describeBundle(_ bundle: NewtypeBundle) -> String {
    let a = echoArrayRef(bundle.arrayRef)
    let d = echoOptDict(bundle.optDictRef)
    let p = echoPage(bundle.page)
    let op = echoOptPage(bundle.optPage)
    let an = echoAnchor(bundle.anchor)
    let aBits = Int(bitPattern: a.rawValue)
    let dBits = d.map { Int(bitPattern: $0.rawValue) } ?? -1
    let pBytes = Array(p.rawValue)
    let opBytes = op.map { Array($0.rawValue) } ?? []
    let anBytes = Array(an.rawValue)
    return "\(aBits) \(dBits) \(pBytes) \(opBytes) \(anBytes)"
}

func newtypeLayouts() -> String {
    let a = "\(MemoryLayout<CGPDFArrayRef>.size)/\(MemoryLayout<CGPDFArrayRef>.stride)/\(MemoryLayout<CGPDFArrayRef>.alignment)"
    let ao = "\(MemoryLayout<CGPDFArrayRef?>.size)/\(MemoryLayout<CGPDFArrayRef?>.stride)/\(MemoryLayout<CGPDFArrayRef?>.alignment)"
    let p = "\(MemoryLayout<NSFileProviderPage>.size)/\(MemoryLayout<NSFileProviderPage>.stride)/\(MemoryLayout<NSFileProviderPage>.alignment)"
    let po = "\(MemoryLayout<NSFileProviderPage?>.size)/\(MemoryLayout<NSFileProviderPage?>.stride)/\(MemoryLayout<NSFileProviderPage?>.alignment)"
    let an = "\(MemoryLayout<NSFileProviderSyncAnchor>.size)/\(MemoryLayout<NSFileProviderSyncAnchor>.stride)/\(MemoryLayout<NSFileProviderSyncAnchor>.alignment)"
    return "arr=\(a) arr?=\(ao) page=\(p) page?=\(po) anchor=\(an)"
}
