class NCH { var n = NC(); var m: NC { NC() }; let l = NC(); subscript(i: Int) -> NC { NC() }; var g: Int { _read { yield 1 } _modify { fatalError() } }; var h: NC { _read { yield n } _modify { yield &n } } }
struct NC: ~Copyable {}
class NCG<T: ~Copyable> { func f() {}; var z: Int = 1; init() {} ; func g(_ x: borrowing T) {} }
