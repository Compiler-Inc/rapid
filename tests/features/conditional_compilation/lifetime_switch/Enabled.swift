#if hasFeature(Lifetimes) && $Lifetimes && !hasFeature(LifetimeDependence)
func selected<T: ~Escapable>(_ value: borrowing T) -> Int {
    #if $Lifetimes
    return 7
    #else
    return 6
    #endif
}
#else
@_lifetime(borrow missing) func selected(_ value: Int) -> Int { 1 }
#endif
