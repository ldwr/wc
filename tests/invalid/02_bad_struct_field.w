import std::io

struct BadStruct {
    x: i64,
    : f64,
}

fn after_error() -> ! {
    io::print("recovered")
    return ok
}
