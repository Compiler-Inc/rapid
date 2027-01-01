struct A8 { var b = B8(); var arr = [1]; subscript(i: Int) -> Int { i } }; struct B8 { var c: Int? = 1 }; class K8 { var z = 1 }
func runKeypathPrint() { print(\A8.b, \A8.b.c, \A8.arr[0], \A8.b.c?.description, \K8.z, \A8.self, \A8[1]); print(type(of: \A8.b), type(of: \K8.z)); debugPrint(\A8.b.c) }
