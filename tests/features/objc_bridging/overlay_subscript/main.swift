import CloudKit

final class Field {
    static let key = "photo"

    func read(_ record: CKRecord?) -> CKAsset? {
        record?[Self.key] as? CKAsset
    }

    func update(_ record: CKRecord, with asset: CKAsset) {
        record[Self.key] = asset
    }
}

print(Field().read(nil) == nil)
