import CoreData

final class Query<Element: NSFetchRequestResult>: NSFetchRequest<NSFetchRequestResult> {}

func query<Element: NSFetchRequestResult>(_ type: Element.Type) -> Query<Element> {
    let result = Query<Element>()
    result.fetchLimit = 17
    return result
}

print(query(NSManagedObject.self).fetchLimit)
