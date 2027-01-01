import CoreGraphics
import FileProvider
import Foundation

struct NewtypeBundle {
    var arrayRef: CGPDFArrayRef
    var optDictRef: CGPDFDictionaryRef?
    var page: NSFileProviderPage
    var optPage: NSFileProviderPage?
    var anchor: NSFileProviderSyncAnchor
}

func makeBundle(_ rawPtr: OpaquePointer, _ dictPtr: OpaquePointer?, _ bytes: [UInt8]) -> NewtypeBundle {
    let page = NSFileProviderPage(Data(bytes))
    let optPage: NSFileProviderPage? = bytes.isEmpty ? nil : NSFileProviderPage(Data(bytes.reversed()))
    let anchor = NSFileProviderSyncAnchor(Data([0xAA, 0xBB]))
    return NewtypeBundle(
        arrayRef: CGPDFArrayRef(rawPtr),
        optDictRef: dictPtr.map { CGPDFDictionaryRef($0) },
        page: page,
        optPage: optPage,
        anchor: anchor
    )
}

func echoArrayRef(_ ref: CGPDFArrayRef) -> CGPDFArrayRef { ref }
func echoOptDict(_ ref: CGPDFDictionaryRef?) -> CGPDFDictionaryRef? { ref }
func echoPage(_ page: NSFileProviderPage) -> NSFileProviderPage { page }
func echoOptPage(_ page: NSFileProviderPage?) -> NSFileProviderPage? { page }
func echoAnchor(_ anchor: NSFileProviderSyncAnchor) -> NSFileProviderSyncAnchor { anchor }
