import AppKit
func a(_ u: any NSPasteboardWriting, _ p: NSPasteboard) -> Int? { u.writingOptions?(forType: .fileURL, pasteboard: p).rawValue.bitWidth }
func a2(_ d: any NSTextInputClient) -> Int? { d.attributedString?().string.count }
@MainActor func a3(_ d: any NSTableViewDelegate, _ t: NSTableView) -> CGFloat? { d.tableView?(t, heightOfRow: 1).rounded() }
