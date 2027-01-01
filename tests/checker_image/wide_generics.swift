struct WideTuple<T1, T2, T3, T4, T5, T6, T7, T8, T9, T10> {
    let ninth: T9
    let tenth: T10
}
class WideBase<T1, T2, T3, T4, T5, T6, T7, T8, T9, T10> {
    let tenth: T10
    init(tenth: T10) { self.tenth = tenth }
}
class WideSub: WideBase<Int, Int, Int, Int, Int, Int, Int, Int, Bool, String> {}

func readNinth(_ w: WideTuple<Int, Int, Int, Int, Int, Int, Int, Int, Bool, String>) -> Bool {
    return w.ninth
}
func readTenth(_ w: WideTuple<Int, Int, Int, Int, Int, Int, Int, Int, Bool, String>) -> String {
    return w.tenth
}
func readSubTenth(_ s: WideSub) -> String {
    return s.tenth
}
func readWidePair(_ w: WideTuple<Int, Int, Int, Int, Int, Int, Int, Int, Bool, String>) -> (Bool, String) {
    return (readNinth(w), readTenth(w))
}

let subTen = readSubTenth(WideSub(tenth: "sub"))
func use(_ w: WideTuple<Int, Int, Int, Int, Int, Int, Int, Int, Bool, String>) -> (Bool, String) {
    return readWidePair(w)
}
let fnType = use
