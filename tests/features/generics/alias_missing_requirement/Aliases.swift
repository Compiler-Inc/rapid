protocol Counted {}
protocol Refined: Counted {}

typealias Entry<T: Counted> = [T]
typealias Restricted<T: Refined> = Entry<T>
typealias Explicit<T> = Entry<T> where T: Counted

struct Local {
    typealias Entry<T> = T
    typealias Plain<T> = Entry<T>
}

typealias Unrestricted<T> = Entry<T>
