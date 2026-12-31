import std::io

/// Demonstrates first-class support for both camelCase and snake_case identifiers.
fn getText(userName: str) -> str {
    var greetingPrefix = "Hello"
    io::print("{greetingPrefix}, {userName}.")
    return userName
}

fn format_user_label(user_name: str, isActive: bool) -> str {
    if isActive {
        return getText(user_name)
    }
    return "inactive"
}

fn main() -> ! {
    var userInput = format_user_label("Ada", true)
    io::print("Resolved: {userInput}")
    return ok
}
