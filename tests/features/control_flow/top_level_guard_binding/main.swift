guard let value = pick("ok") else {
    fatalError("missing")
}

do {
    let wrapped = "got:\(value)"
    print(wrapped)
}
