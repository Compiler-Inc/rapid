struct T { var a = 1 { didSet { print(oldValue) } }
 var b = 1 { didSet { print(b) } willSet(next) { print(next) } }
 var c = 1 { didSet(old) { print(old) } }
 var d = 1 { didSet(old) { } } 
 var e = 1 { didSet { let k = { [oldValue] in oldValue }; print(k()) } }
 var f = 1 { didSet /* { */ { print("oldValue") } }
}
var t = T(); t.a = 2; t.b = 2; t.c = 3; t.d = 4; t.e = 5; t.f = 6
var g = 1 { didSet { print(oldValue) } }
g = 3
