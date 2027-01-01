func useNames() {
    var settings = Settings()
    settings.width = 3
    settings.height = 1
    settings.width = nil
    print(settings.width as Any, settings.height ?? 0, settings.values.count)
    print(Commands().run(4), Keys.first, Keys.own)
    print([settings, Settings(values: ["height": 5])].map(\.height))
    print(settings[keyPath: \.height] as Any)
}
