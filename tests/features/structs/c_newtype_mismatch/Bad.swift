import CoreGraphics
import FileProvider
import Foundation

func badPointer(_ ref: CGPDFArrayRef) -> CGPDFDictionaryRef {
    return ref
}

func badPage(_ anchor: NSFileProviderSyncAnchor) -> NSFileProviderPage {
    return anchor
}

func badInit() -> NSFileProviderPage {
    return NSFileProviderPage(rawValue: "not data")
}
