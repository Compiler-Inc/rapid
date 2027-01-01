#if hasFeature(LifetimeDependence) && $LifetimeDependence && !hasFeature(Lifetimes)
func selected<T: ~Escapable>(_ value: borrowing T) -> Int {
    return 9
}
#else
@lifetime(borrow missing) func selected(_ value: Int) -> Int { 1 }
#endif
