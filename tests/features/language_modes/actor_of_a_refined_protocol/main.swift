@MainActor func show() {
    var shape: any Shape = Box()
    print(measure(&shape), shape.name)
    print(height(Box()), dot(Dot()))
    print(subtitle(Page()))
    print(Box().isolated())
}
await show()
