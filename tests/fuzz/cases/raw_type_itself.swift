// fuzz: error
enum E: E { case a }
enum F: G { case a }
enum G: F { case a }
