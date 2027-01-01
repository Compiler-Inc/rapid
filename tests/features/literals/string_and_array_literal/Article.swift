struct Article {
    let title: Tag
    var tags: TagList = ["draft", "unread"]
}

func publish(_ article: Article) -> Article {
    var copy = article
    copy.tags = ["public"]
    copy.tags.add("fresh from the garden press")
    copy.tags.pinned = true
    return copy
}

func line(_ article: Article) -> String {
    return "\(article.title.text): \(article.tags.text) \(article.tags.pinned)"
}
