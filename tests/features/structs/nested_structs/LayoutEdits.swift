func shift(_ point: inout Layout.Point, by amount: Double) {
    point.x += amount
    point.y -= amount
}

func swapEdges(_ layout: Layout) -> Layout {
    var result = layout
    result.top = layout.bottom
    result.bottom = layout.top
    result.bottom.corner.y = 0.125
    return result
}

func text(_ edge: Layout.Edge) -> String {
    return "\(edge.width) \(edge.visible) \(edge.corner.x) \(edge.corner.y)"
}
