final class Kitchen: Oven {
    let recipe: Recipe

    init(title: String, servings: Int, degrees: Double) throws {
        recipe = try Recipe(title: title, servings: servings)
        try super.init(model: "gas \(servings)", degrees: degrees)
    }
}

func attempt(_ title: String, _ servings: Int, _ degrees: Double) -> String {
    do {
        let kitchen = try Kitchen(title: title, servings: servings, degrees: degrees)
        return "\(kitchen.recipe.title) for \(kitchen.recipe.servings) at \(kitchen.degrees) in \(kitchen.model)"
    } catch RecipeError.tooMany(let count, let limit) {
        return "\(count) is over \(limit)"
    } catch RecipeError.badOven(let model) {
        return "bad oven \(model)"
    } catch {
        return "failed: \(error)"
    }
}
