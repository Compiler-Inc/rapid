import AppKit
final class Source: NSObject, NSTableViewDataSource, NSTableViewDelegate {
    var rows = ["a", "b", "c"]
    func numberOfRows(in tableView: NSTableView) -> Int { rows.count }
    func tableView(_ tableView: NSTableView, objectValueFor column: NSTableColumn?, row: Int) -> Any? { rows[row] }
    func tableView(_ tableView: NSTableView, heightOfRow row: Int) -> CGFloat { CGFloat(row * 2 + 10) }
    func tableView(_ tableView: NSTableView, shouldSelectRow row: Int) -> Bool { row != 1 }
}
@MainActor func go() {
    let t = NSTableView(), s = Source()
    t.addTableColumn(NSTableColumn(identifier: NSUserInterfaceItemIdentifier("c")))
    t.dataSource = s
    t.delegate = s
    t.reloadData()
    print(t.numberOfRows, t.delegate === s, t.dataSource?.numberOfRows?(in: t) ?? -1)
    print(t.dataSource?.tableView?(t, objectValueFor: nil, row: 2) as? String ?? "none")
    withExtendedLifetime(s) {}
}
@MainActor func run() { go() }
