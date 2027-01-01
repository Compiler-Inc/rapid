@_rawLayout(size: 8, alignment: 8) struct Cell: ~Copyable { init() { } }
struct Lock: ~Copyable { let cell: Cell; let r: R; deinit { after() } }
@_rawLayout(like: T) struct Slots<T: ~Copyable>: ~Copyable { init() { } }
struct N: ~Copyable { let n: Int; deinit { } }
final class R { }
final class Keeper { let lock: Lock; init() { lock = Lock(cell: Cell(), r: R()) } }
func touch(_ c: borrowing Cell) { }
func after() { }
