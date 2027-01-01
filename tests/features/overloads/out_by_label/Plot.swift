import Charts

/// Charts adds String.init?(primitivePlottable:). A call without that label never means it.
func isPlottable(_ value: Any) -> Bool { value is any Plottable }
