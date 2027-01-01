class G<T> { func f(_ t: T) -> T { t }; init(_ t: T) {} }
class GS<T>: G<[T]> { override func f(_ t: [T]) -> [T] { t } }
