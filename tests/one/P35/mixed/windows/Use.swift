import AppKit

@MainActor func useSheet() {
    let sheet = Sheet()
    sheet.loadViewIfNeeded()
    sheet.click()
    sheet.click()
    say("\(sheet.clicks) \(sheet.view.frame.width)")
    sheet.view.layoutSubtreeIfNeeded()
}

@MainActor func usePanel() {
    let panel = Panel(size: NSSize(width: 100, height: 50))
    panel.contentViewController = Sheet()
    say("\(panel.title) \(panel.canBecomeKey) \(panel.styleMask.contains(.closable))")
    panel.close()
}
