final class Memo: Document {}

func archive(_ documents: [Document]) -> [String] {
    var lines: [String] = []
    for document in documents {
        let revision = document.save()
        document.rating = Double(revision) / 2
        lines.append(document.header())
    }
    return lines
}
