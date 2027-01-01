func bannerSet() -> [Banner] {
    return [
        Banner(),
        Banner("sale"),
        Banner(width: 33),
        Banner("open", margin: -1),
        Banner("closed", width: 7, border: true, margin: 0.25),
    ]
}

func show(_ banner: Banner) -> String {
    return "\(banner.text) \(banner.width) \(banner.border) \(banner.margin)"
}

func show(_ poster: Poster) -> String {
    return "\(show(poster.banner)) x\(poster.copies) \(poster.note ?? "no note")"
}

func smallPoster() -> Poster {
    return Poster(copies: 3)
}
