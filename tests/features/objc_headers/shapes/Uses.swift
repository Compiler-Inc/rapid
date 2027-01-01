import Foundation

func subscripts(_ shelf: Shelf) {
    shelf["a"] = "one"
    shelf["b"] = "two"
    print(shelf["a"] ?? "none", shelf["b"] ?? "none", shelf["c"] ?? "none")
    shelf["b"] = nil
    shelf["a"]? += "!"
    print(shelf["a"] ?? "none", shelf["b"] ?? "none")
    print(shelf[3], shelf[0])
    shelf[3] = 12
    shelf[3] = NSNumber(value: shelf[3].intValue + 1)
    print(shelf[3])

    let drawer = Drawer(), open = OpenDrawer()
    open[1] = "pot"
    print(drawer[1], open[0], open[1])
}

func names(_ shelf: Shelf) {
    print(ShelfDefaultLabel, ShelfRoom, shelf_twice(21), shelf_twice(101), shelf_count(.steel), shelf_count(KindOfShelf.wood))
    print(shelf.kind(of: "plain", marks: [.old, .rare]).rawValue, shelf.kind(of: ShelfDefaultLabel, marks: .old).rawValue)
    let spot = shelf.spot()
    print(spot.row, spot.column, ShelfSpot(row: 1, column: 2).column)

    print(Notification.Name.ShelfDidFill.rawValue, NSNotification.Name.shelfDidEmpty.rawValue)
    let watch = NotificationCenter.default.addObserver(forName: .ShelfDidFill, object: nil, queue: nil) { note in
        print("got", note.name.rawValue)
    }
    NotificationCenter.default.post(name: .ShelfDidFill, object: nil)
    NotificationCenter.default.post(name: .shelfDidEmpty, object: nil)
    NotificationCenter.default.removeObserver(watch)

    Shelf.runTest { print($0) }
    let change = Shelf.change()
    print(change(5) as? String ?? "nil", change(nil) == nil)
}

func search(_ shelf: Shelf) async {
    let there: String? = try? await shelf.findText("a")
    print(there ?? "nothing")
    do {
        let missing: String? = try await shelf.findText("z")
        print(missing ?? "nothing")
        let sure: String = try await shelf.findSure("a")
        print(sure)
        print(try await shelf.findSure("z"))
    } catch {
        print((error as NSError).domain, (error as NSError).code)
    }
}

func errors() {
    var problem: NSError?
    print(shelf_check(2, &problem), problem == nil, shelf_check(-3, &problem), problem?.code ?? 0, shelf_check(0, nil))
}
