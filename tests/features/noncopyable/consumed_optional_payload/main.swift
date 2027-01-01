struct Token: ~Copyable {
    var id: Int
    deinit { print("end", id) }
    consuming func finish() { print("finish", id) }
}

func force<T: ~Copyable>(_ item: consuming T?) -> T { item! }

func check(_ start: consuming Token?) {
    var item: Token! = start
    item?.finish()
    item = Token(id: 2)
    item.finish()
    item = Token(id: 3)
    item!.finish()
    force(Token(id: 4)).finish()
}

check(Token(id: 1))
check(nil)
