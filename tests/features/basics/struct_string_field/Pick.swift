func heavier(_ a: Tag, _ b: Tag) -> Tag {
    return a.weight > b.weight ? a : b
}

func title(_ tag: Tag) -> String {
    return tag.name
}
