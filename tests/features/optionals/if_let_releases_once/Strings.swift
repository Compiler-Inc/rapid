func say(_ text: String?) {
    if let t = text { print(t) }
}

func sayOrDash(_ text: String?) {
    if let t = text { print(t) } else { print("-") }
}

func textOr(_ text: String?, _ other: String) -> String {
    if let t = text { return t }
    return other
}

func textElse(_ text: String?, _ other: String) -> String {
    if let t = text { return t } else { return other }
}
