import CoreData

class Record: NSManagedObject {
    @NSManaged var title: String
    @NSManaged var visits: Int32
}
final class Entry: Record {
    convenience init(_ entity: NSEntityDescription, _ text: String) {
        self.init(entity: entity, insertInto: nil)
        title = text
        visits = 1
    }
}
let entity = NSEntityDescription()
entity.name = "Entry"
entity.managedObjectClassName = NSStringFromClass(Entry.self)
let name = NSAttributeDescription()
name.name = "title"
name.attributeType = .stringAttributeType
let count = NSAttributeDescription()
count.name = "visits"
count.attributeType = .integer32AttributeType
entity.properties = [name, count]
let item = Entry(entity, "test")
item.visits += 1
print(item[keyPath: \Entry.title], item.visits)
