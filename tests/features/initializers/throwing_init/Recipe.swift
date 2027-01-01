enum RecipeError: Error {
    case noTitle
    case tooMany(Int, limit: Int)
    case badOven(String)
}

struct Recipe {
    let title: String
    let servings: Int

    init(title: String, servings: Int) throws {
        guard !title.isEmpty else { throw RecipeError.noTitle }
        self.title = title
        guard servings <= 24 else { throw RecipeError.tooMany(servings, limit: 24) }
        self.servings = servings
    }
}

class Oven {
    let model: String
    var degrees: Double

    init(model: String, degrees: Double) throws {
        self.model = model
        self.degrees = degrees
        if degrees > 300 { throw RecipeError.badOven(model) }
    }
}
