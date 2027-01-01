import Foundation

for text in ["{}", "{\"dot\":{},\"circle\":{\"radius\":1}}", "{\"circle\":{\"radius\":2.5}}", "{\"circle\":{}}",
             "{\"named\":{\"name\":\"a\",\"size\":3}}", "{\"other\":{}}"] {
    do {
        print(try JSONDecoder().decode(Shape.self, from: Data(text.utf8)))
    } catch {
        print(type(of: error), (error as NSError).domain, (error as NSError).code)
        if case DecodingError.typeMismatch(let type, let context)? = error as? DecodingError {
            print(type, context.debugDescription, context.codingPath.count, context.underlyingError == nil)
        }
    }
}
